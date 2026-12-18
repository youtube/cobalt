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
"""Validate CI test results and generate shepherd_report.json."""

import datetime
import glob
import json
import os
import subprocess
import sys

_REPO_ROOT = os.path.abspath(
    os.path.join(os.path.dirname(__file__), '..', '..', '..'))
_JUNIT_PARSER = os.path.join(_REPO_ROOT, 'cobalt', 'tools',
                             'junit_mini_parser.py')


def non_required_targets(expected_tests_json):
  """Return target names marked non-required in EXPECTED_TESTS_JSON."""
  if not expected_tests_json.strip():
    return set()
  return {
      item['target'].split(':')[-1]
      for item in json.loads(expected_tests_json)
      if item.get('required') is False
  }


def split_xmls(xml_files, targets):
  """Partition xml_files into (required_xmls, non_required_xmls)."""
  suffixes = ('_testoutput.xml', '_result.xml', '.xml')
  nr_names = {f'{target}{suffix}' for target in targets for suffix in suffixes}
  required, non_required = [], []
  for xml_file in xml_files:
    if os.path.basename(xml_file) in nr_names:
      non_required.append(xml_file)
    else:
      required.append(xml_file)
  return required, non_required


def parse_junit_failures(xml_files):
  """Run junit_mini_parser.py on xml_files and return parsed failure dict."""
  if not xml_files:
    return {}
  proc = subprocess.run(
      [sys.executable, _JUNIT_PARSER, *xml_files],
      stdout=subprocess.PIPE,
      text=True,
      check=False,
  )
  try:
    data = json.loads(proc.stdout)
  except ValueError:
    data = None
  if (proc.returncode not in (0, 1) or not isinstance(data, dict) or
      not isinstance(data.get('failing_tests'), dict)):
    print(
        f'::error::junit_mini_parser.py failed (exit {proc.returncode}).',
        file=sys.stderr,
    )
    raise SystemExit(1)
  return data


def main():
  """Collect test results, write shepherd_report.json, and validate status."""
  xml_files = sorted(glob.glob('results/**/*.xml', recursive=True))
  targets = non_required_targets(os.environ['EXPECTED_TESTS_JSON'])
  required_xmls, non_required_xmls = split_xmls(xml_files, targets)
  required_failures = parse_junit_failures(required_xmls)
  non_required_failures = parse_junit_failures(non_required_xmls)
  checks = {
      job_name: job_data.get('result')
      for job_name, job_data in json.loads(os.environ['NEEDS_JSON']).items()
  }
  report = {
      'platform':
          os.environ['PLATFORM_INPUT'],
      'platform_name':
          os.environ['PLATFORM_NAME'],
      'workflow':
          os.environ['WORKFLOW_NAME'],
      'run_id':
          os.environ['RUN_ID'],
      'run_attempt':
          os.environ['RUN_ATTEMPT'],
      'run_url':
          os.environ['RUN_URL'],
      'completed_at':
          datetime.datetime.now(datetime.timezone.utc
                               ).strftime('%Y-%m-%dT%H:%M:%SZ'),
      'checks':
          checks,
      'test_failures':
          required_failures,
      'non_required_test_failures':
          non_required_failures,
  }
  with open('shepherd_report.json', 'w', encoding='utf-8') as report_file:
    report_file.write(json.dumps(report, indent=2, ensure_ascii=False) + '\n')

  failing_jobs = [
      job_name for job_name, status in checks.items()
      if status in ('failure', 'cancelled')
  ]
  failed_count = sum(
      len(failures)
      for failures in required_failures.get('failing_tests', {}).values())
  if failed_count > 0 or failing_jobs:
    jobs_str = ', '.join(failing_jobs) or 'none'
    print(f'::error title=Platform Validation Failed::'
          f'Failing jobs: {jobs_str}, Failed tests: {failed_count}')
    return 1
  print('Platform validation passed.')
  return 0


if __name__ == '__main__':
  sys.exit(main())
