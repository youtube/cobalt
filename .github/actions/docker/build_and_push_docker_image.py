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
"""Builds a docker compose service image and pushes it to its registry.

Implements the `Build and Push Docker Image` step of the docker action and reads
its inputs from that step's environment.
"""

import os
import random
import subprocess
import sys
import time

PUSH_ATTEMPTS = 5


def _docker(*args: str) -> bool:
  """Echoes and runs a docker command. Returns whether it succeeded."""
  command = ['docker', *args]
  print('+ ' + ' '.join(command), file=sys.stderr, flush=True)
  return subprocess.run(command, check=False).returncode == 0


def main() -> int:
  """Builds a docker compose service image and pushes it to its registry."""
  service = os.environ['DOCKER_SERVICE']
  image = os.environ['DOCKER_COMPOSE_IMAGE']
  sha_ref = f"{image}:{os.environ['DOCKER_CONTENT_SHA']}"

  if not (_docker('compose', 'build', service) and
          _docker('tag', image, sha_ref)):
    return 1

  # Tag and push only the content SHA image (never --all-tags) with jittered
  # retries so concurrent postsubmit jobs recover cleanly from GHCR upload
  # contention.
  for attempt in range(1, PUSH_ATTEMPTS + 1):
    if _docker('push', sha_ref):
      break
    if attempt < PUSH_ATTEMPTS:
      time.sleep(attempt * 2 + random.randrange(5))
  else:
    print(
        f'::error::Failed to push {sha_ref} after {PUSH_ATTEMPTS} attempts.',
        flush=True)
    return 1

  # Push floating branch/PR tag best-effort for convenience only (CI pulls by
  # content SHA).
  floating_tag = os.environ.get('DOCKER_FLOATING_TAG', '')
  if floating_tag:
    floating_ref = f'{image}:{floating_tag}'
    if not (_docker('tag', image, floating_ref) and
            _docker('push', floating_ref)):
      print(
          f'::warning::Failed to push convenience tag {floating_ref}; '
          'ignoring.',
          flush=True)
  return 0


if __name__ == '__main__':
  sys.exit(main())
