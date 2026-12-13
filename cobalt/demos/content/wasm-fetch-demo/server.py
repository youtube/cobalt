#!/usr/bin/env python3
# Copyright 2026 The Cobalt Authors. All Rights Reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
"""The server of the Wasm fetch demo.

  cobalt/demos/content/wasm-fetch-demo/server.py [--port PORT]

It serves the files of the demo, and what the app of the demo asks for, on two
ports of 127.0.0.1: PORT, which is 8000 if not given, and PORT + 1. The page is
loaded from the first one. The second one is the same server at another
origin, for the requests of the app that leave the origin of the page.

What the app asks for is under /api/. With `cors=1` in its query, a response
allows the origin that asks, with credentials, as CORS has it. Without it, a
response has no header of CORS: a page of another origin can't read it.

  /api/bytes?size=N&chunk=C&delay_ms=D&chunked=1
      N bytes, the byte at index i being pattern(i), sent C bytes at a time
      with D milliseconds between two pieces. With chunked=1 the response has
      no Content-Length.
  /api/echo
      The body of the request. Its headers say what the request was:
      X-Echo-Method, X-Echo-Cookie, X-Echo-Referer, X-Echo-Content-Type,
      X-Echo-Custom, which has the X-Demo-Header of the request, and
      X-Echo-Has-Custom, which is "yes" if the request has that header, also
      with no value, and "no" if not. X-Secret is a header that a response of
      CORS does not expose.
  /api/status?code=N
      The status N, with the body "status N".
  /api/empty
      The status 204, and no body.
  /api/redirect?to=PATH
      A redirect to PATH.
  /api/truncated
      A response that says it has 100,000 bytes, sends 1,000, and closes the
      connection.
"""

import argparse
import http.server
import os
import socket
import sys
import threading
import time
import urllib.parse

_DEMO_DIR = os.path.dirname(os.path.realpath(__file__))

# The headers of /api/echo that a response of CORS exposes. X-Secret is not
# one of them.
_EXPOSED_HEADERS = ('X-Echo-Method, X-Echo-Cookie, X-Echo-Referer, '
                    'X-Echo-Content-Type, X-Echo-Custom, X-Echo-Has-Custom')


def pattern(index):
  """The byte at `index` of a body of /api/bytes: app/src/lib.rs has the
    same."""
  return ((index * 131) ^ (index >> 8)) & 0xff


class Handler(http.server.SimpleHTTPRequestHandler):
  """Serves the files of the demo, and /api/."""

  # A response can be chunked, and a connection is kept.
  protocol_version = 'HTTP/1.1'
  extensions_map = dict(http.server.SimpleHTTPRequestHandler.extensions_map,
                        **{'.wasm': 'application/wasm'})

  def __init__(self, *args, **kwargs):
    super().__init__(*args, directory=_DEMO_DIR, **kwargs)

  def end_headers(self):
    # The files of the demo change between two runs.
    self.send_header('Cache-Control', 'no-store')
    super().end_headers()

  def _is_api(self):
    return urllib.parse.urlsplit(self.path).path.startswith('/api/')

  def do_GET(self):  # pylint: disable=invalid-name
    if self._is_api():
      self._api()
    else:
      super().do_GET()

  def do_HEAD(self):  # pylint: disable=invalid-name
    if self._is_api():
      self._api()
    else:
      super().do_HEAD()

  def do_POST(self):  # pylint: disable=invalid-name
    self._api()

  def do_PUT(self):  # pylint: disable=invalid-name
    self._api()

  def do_DELETE(self):  # pylint: disable=invalid-name
    self._api()

  def do_PATCH(self):  # pylint: disable=invalid-name
    self._api()

  def do_OPTIONS(self):  # pylint: disable=invalid-name
    self._api()

  def _cors_headers(self, cors):
    """The headers that allow the origin of the request, if `cors`."""
    if not cors:
      return
    self.send_header('Access-Control-Allow-Origin',
                     self.headers.get('Origin', '*'))
    self.send_header('Access-Control-Allow-Credentials', 'true')
    self.send_header('Access-Control-Expose-Headers', _EXPOSED_HEADERS)
    self.send_header('Vary', 'Origin')

  def _respond(self, status, body, cors, headers=()):
    """A response with a Content-Length. A HEAD gets no body."""
    self.send_response(status)
    self._cors_headers(cors)
    for name, value in headers:
      self.send_header(name, value)
    if status != 204:
      self.send_header('Content-Length', str(len(body)))
    self.end_headers()
    if self.command != 'HEAD' and status != 204:
      self.wfile.write(body)

  def _api(self):
    url = urllib.parse.urlsplit(self.path)
    query = urllib.parse.parse_qs(url.query)

    def number(name, default):
      try:
        return int(query[name][0])
      except (KeyError, ValueError):
        return default

    cors = query.get('cors') == ['1']
    request_body = self.rfile.read(int(self.headers.get('Content-Length', 0)))
    name = url.path[len('/api/'):]

    if (self.command == 'OPTIONS' and
        self.headers.get('Access-Control-Request-Method')):
      # A preflight of CORS: allows what the request is going to be, or
      # nothing.
      self.send_response(204 if cors else 403)
      if cors:
        self._cors_headers(cors)
        self.send_header('Access-Control-Allow-Methods',
                         self.headers['Access-Control-Request-Method'])
        self.send_header('Access-Control-Allow-Headers',
                         self.headers.get('Access-Control-Request-Headers', ''))
      else:
        self.send_header('Content-Length', '0')
      self.end_headers()
      return

    if name == 'bytes':
      self._bytes(
          number('size', 0), max(1, number('chunk', 65536)),
          number('delay_ms', 0),
          query.get('chunked') == ['1'], cors)
    elif name == 'echo':
      self._respond(
          200, request_body, cors,
          (('Content-Type', 'application/octet-stream'),
           ('X-Echo-Method', self.command),
           ('X-Echo-Cookie', self.headers.get('Cookie', '')),
           ('X-Echo-Referer', self.headers.get('Referer', '')),
           ('X-Echo-Content-Type', self.headers.get('Content-Type', '')),
           ('X-Echo-Custom', self.headers.get('X-Demo-Header', '')),
           ('X-Echo-Has-Custom',
            'yes' if 'X-Demo-Header' in self.headers else 'no'),
           ('X-Secret', 'hidden')))
    elif name == 'status':
      code = number('code', 200)
      self._respond(code, f'status {code}'.encode(), cors,
                    (('Content-Type', 'text/plain'),))
    elif name == 'empty':
      self._respond(204, b'', cors)
    elif name == 'redirect':
      self._respond(302, b'', cors, (('Location', query['to'][0]),))
    elif name == 'truncated':
      self.send_response(200)
      self._cors_headers(cors)
      self.send_header('Content-Type', 'application/octet-stream')
      self.send_header('Content-Length', '100000')
      self.end_headers()
      self.wfile.write(bytes(pattern(i) for i in range(1000)))
      self.wfile.flush()
      # The response is not whole: the connection goes.
      self.close_connection = True
      try:
        self.connection.shutdown(socket.SHUT_RDWR)
      except OSError:
        pass
    else:
      self._respond(404, b'no such thing', cors,
                    (('Content-Type', 'text/plain'),))

  def _bytes(self, size, chunk, delay_ms, chunked, cors):
    self.send_response(200)
    self._cors_headers(cors)
    self.send_header('Content-Type', 'application/octet-stream')
    if chunked:
      self.send_header('Transfer-Encoding', 'chunked')
    else:
      self.send_header('Content-Length', str(size))
    self.end_headers()
    if self.command == 'HEAD':
      return
    try:
      for start in range(0, size, chunk):
        piece = bytes(
            pattern(i) for i in range(start, min(size, start + chunk)))
        if chunked:
          self.wfile.write(b'%x\r\n' % len(piece) + piece + b'\r\n')
        else:
          self.wfile.write(piece)
        self.wfile.flush()
        if delay_ms:
          time.sleep(delay_ms / 1000)
      if chunked:
        self.wfile.write(b'0\r\n\r\n')
    except (BrokenPipeError, ConnectionResetError):
      # The app has closed the request.
      self.close_connection = True


def main(argv):
  parser = argparse.ArgumentParser(
      description='The server of the Wasm fetch demo.')
  parser.add_argument(
      '--port',
      type=int,
      default=8000,
      help='the port of the page: the other origin is at the next one '
      '(default: 8000)')
  args = parser.parse_args(argv)
  servers = [
      http.server.ThreadingHTTPServer(('127.0.0.1', port), Handler)
      for port in (args.port, args.port + 1)
  ]
  for server in servers:
    threading.Thread(target=server.serve_forever, daemon=True).start()
  print(
      f'The page of the demo: http://127.0.0.1:{args.port}/index.html',
      flush=True)
  try:
    threading.Event().wait()
  except KeyboardInterrupt:
    pass
  return 0


if __name__ == '__main__':
  sys.exit(main(sys.argv[1:]))
