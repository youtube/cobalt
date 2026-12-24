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
"""Tests for the RDK deployment script.

This module provides unit tests for deploy_rdk.py using mocks to verify
the construction of shell commands and the execution flow without
requiring actual hardware or builds.
"""

import importlib.util
import os
from pathlib import Path
import sys
import subprocess
import unittest
from unittest import mock

# Dynamically import the script to test since it's not in the python path.
_SCRIPT_DIR = Path(__file__).parent
_DEPLOY_RDK_PATH = _SCRIPT_DIR / "deploy_rdk.py"

spec = importlib.util.spec_from_file_location("deploy_rdk", str(_DEPLOY_RDK_PATH))
deploy_rdk = importlib.util.module_from_spec(spec)
if spec.loader:
    spec.loader.exec_module(deploy_rdk)


def _exists_except_rdk7_sysroot(path):
    """Fakes a filesystem where everything exists except an RDK 7 toolchain."""
    return "armv8a-rdk-linux" not in str(path)


def _device_that_extracts(cmd, *args, **kwargs):
    """Fakes a device that prints nothing except when it extracts the archive."""
    return deploy_rdk.EXTRACTED_MARKER if "tar -xzf" in str(cmd) else ""


class TestDeployRdk(unittest.TestCase):
    """Unit tests for the deploy_rdk script."""

    def setUp(self):
        """Sets up mocks for all system-level calls."""
        super().setUp()
        self.mock_run = mock.patch.object(deploy_rdk, "run_command").start()
        def run_cmd_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else str(cmd)
            if "cat /version.txt" in cmd_str:
                return "imagename: RDK_V6\ncustom version: RDK_V6_AH212_20260420\n"
            if "tar -xzf" in cmd_str:
                return deploy_rdk.EXTRACTED_MARKER
            return "Everything is up-to-date"
        self.mock_run.side_effect = run_cmd_side_effect

        self.mock_sub_run = mock.patch("subprocess.run").start()
        def sub_run_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\ntest_device\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="MODEL_NAME=AH212\n")
            elif "cat /version.txt" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="custom version: RDK_V6_AH212_20260420\n")
            elif "readlink /usr/lib/libloader_app.so" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="/data/out_cobalt/libloader_app.so\n")
            return mock.MagicMock(returncode=0, stdout="")
        self.mock_sub_run.side_effect = sub_run_side_effect

        # Mock filesystem and environment
        mock.patch("time.sleep").start()
        mock.patch.dict(os.environ).start()
        mock.patch("os.path.exists", side_effect=_exists_except_rdk7_sysroot).start()
        mock.patch("pathlib.Path.exists", return_value=True).start()
        mock.patch("pathlib.Path.read_text", return_value="starboard_level_final_executable_type = \"shared_library\"\n").start()
        mock.patch("pathlib.Path.read_bytes", return_value=b"").start()
        mock.patch("pathlib.Path.write_text").start()
        mock.patch("pathlib.Path.mkdir").start()
        mock.patch("pathlib.Path.unlink").start()
        mock.patch("os.remove").start()
        mock.patch("os.makedirs").start()
        self.mock_exit = mock.patch("sys.exit").start()

    def tearDown(self):
        """Cleans up all active mocks."""
        mock.patch.stopall()
        super().tearDown()

    def test_reset_only(self):
        """Verifies --reset flag runs rdkDisplay remove and exits early."""
        with mock.patch("sys.argv", ["deploy_rdk.py", "--reset"]):
            deploy_rdk.main()

        found_reset = any(
            "rdkDisplay remove" in str(call) for call in self.mock_run.call_args_list
        )
        self.assertTrue(found_reset, "rdkDisplay remove was not called for --reset")

    def test_plugin_mode_packaging(self):
        """Verifies targets and tar command for plugin mode."""
        self.mock_run.side_effect = _device_that_extracts

        argv = ["deploy_rdk.py", "--force-deploy"]
        with mock.patch("sys.argv", argv):
            deploy_rdk.main()

        # Check targets built: cobalt_loader
        build_call = next(call for call in self.mock_run.call_args_list 
                         if "autoninja" in str(call))
        targets = build_call[0][0]
        self.assertIn("cobalt_loader", targets)

        # Check tar command: robust flag order -czvf, -T <deps_file>, then -C <out_dir>
        tar_call = next(call for call in self.mock_run.call_args_list 
                       if "tar" in str(call))
        tar_args = tar_call[0][0]
        self.assertIn("-czvf", tar_args)
        self.assertIn("-T", tar_args)
        self.assertIn("-C", tar_args)
        self.assertIn("cobalt_loader.runtime_deps", str(tar_args))
        self.assertIn("libloader_app.so", tar_args)

    def test_plugin_mode_launch(self):
        """Verifies plugin mode uses deactivate -> sleep -> activate sequence."""
        self.mock_run.side_effect = _device_that_extracts

        argv = ["deploy_rdk.py", "--run", "--force-deploy"]
        with mock.patch("sys.argv", argv):
            deploy_rdk.main()

        full_remote_cmd = ""
        for call_args in self.mock_run.call_args_list:
            cmd_arg = str(call_args[0][0])
            if "Controller.1.activate" in cmd_arg:
                full_remote_cmd = cmd_arg
                break

        self.assertIn("Controller.1.deactivate", full_remote_cmd)
        self.assertIn("Controller.1.activate", full_remote_cmd)
        self.assertIn("YouTube", full_remote_cmd)
        self.assertIn("bash -l -c", full_remote_cmd)
        self.assertIn("/data/out_cobalt", full_remote_cmd)

    def test_plugin_mode_deeplink_launch(self):
        """Verifies plugin mode activates YouTube and executes YouTube.deeplink JSON-RPC call."""
        def run_cmd_mock(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else str(cmd)
            if "cat /version.txt" in cmd_str:
                return "imagename: RDK_V6\ncustom version: RDK_V6_AH212_20260420\n"
            elif "Controller.1.configuration@YouTube" in cmd_str:
                return '{"jsonrpc":"2.0","id":1,"result":{"url":"https://www.youtube.com/tv","sbmainargs":[]}}'
            elif "tar -xzf" in cmd_str:
                return deploy_rdk.EXTRACTED_MARKER
            return "Everything is up-to-date"

        self.mock_run.side_effect = run_cmd_mock

        argv = ["deploy_rdk.py", "--run", "--force-deploy", "--deeplink", "v=dQw4w9WgXcQ"]
        with mock.patch("sys.argv", argv):
            deploy_rdk.main()

        deeplink_call = next((call for call in self.mock_run.call_args_list 
                             if "YouTube.deeplink" in str(call)), None)
        self.assertIsNotNone(deeplink_call)
        self.assertIn("v=dQw4w9WgXcQ", str(deeplink_call[0][0]))

        activate_call = next((call for call in self.mock_run.call_args_list 
                             if "Controller.1.activate" in str(call)), None)
        self.assertIsNotNone(activate_call)

    def test_only_lib_flag(self):
        """Verifies that --only-lib pushes the lz4 file to correct folder."""
        self.mock_run.side_effect = lambda *args, **kwargs: ""

        argv = ["deploy_rdk.py", "--only-lib", "--force-deploy"]
        with mock.patch("sys.argv", argv):
            deploy_rdk.main()

        found_remote_dir = False
        found_push = False
        for call_args in self.mock_run.call_args_list:
            cmd = call_args[0][0]
            cmd_str = str(cmd)
            if "mkdir -p /data/out_cobalt/app/cobalt/lib" in cmd_str:
                found_remote_dir = True
            if (
                "push" in cmd_str
                and "libcobalt.lz4" in cmd_str
                and "/data/out_cobalt/app/cobalt/lib" in cmd_str
            ):
                found_push = True

        self.assertTrue(found_remote_dir, "Did not create remote lib directory")
        self.assertTrue(found_push, "Did not push libcobalt.lz4 to correct folder")

    def test_device_id_flag_skips_auto_detection(self):
        """Verifies --device-id targets the given serial without auto-detecting."""
        self.mock_run.side_effect = None
        self.mock_run.return_value = ""

        argv = [
            "deploy_rdk.py", "--only-lib", "--force-deploy",
            "--device-id", "localhost:44133"
        ]
        with mock.patch.object(deploy_rdk, "get_device_id") as mock_detect:
            with mock.patch("sys.argv", argv):
                deploy_rdk.main()
            mock_detect.assert_not_called()

        calls = [str(c) for c in self.mock_run.call_args_list]
        self.assertTrue(
            any("localhost:44133" in c for c in calls),
            "Commands were not addressed to the requested device serial")

    def test_device_id_and_device_ip_are_mutually_exclusive(self):
        """Verifies passing both --device-id and --device-ip is rejected."""
        argv = [
            "deploy_rdk.py", "--device-id", "localhost:44133",
            "--device-ip", "192.0.2.10"
        ]
        with mock.patch("sys.argv", argv), mock.patch(
                "sys.exit", side_effect=SystemExit) as mock_exit:
            with self.assertRaises(SystemExit):
                deploy_rdk.main()
        mock_exit.assert_called_once_with(1)

    def test_revert_c25(self):
        """Verifies --revert-c25 runs chCobalt c25 and reboot -f."""
        self.mock_run.side_effect = None
        self.mock_run.return_value = "/data/out_cobalt/libloader_app.so"
        with mock.patch("sys.argv", ["deploy_rdk.py", "--revert-c25"]):
            deploy_rdk.main()

        calls = [str(c) for c in self.mock_run.call_args_list]
        self.assertTrue(any("chCobalt c25" in c for c in calls), "chCobalt c25 not called")
        reboot_call = next(c for c in self.mock_run.call_args_list if "reboot" in str(c[0][0]))
        self.assertEqual(reboot_call[0][0][-1], "/sbin/reboot -f")

    def test_no_rbe_flag(self):
        """Verifies --no-rbe flag passes --no-rbe to GN."""
        self.mock_run.side_effect = _device_that_extracts
        with mock.patch.dict(os.environ, {"RDK_HOME": "/mock/rdk/home"}):
            with mock.patch("sys.argv", ["deploy_rdk.py", "--no-rbe", "--force-deploy"]):
                deploy_rdk.main()

        gn_call = next(c for c in self.mock_run.call_args_list if "gn.py" in str(c))
        self.assertIn("--no-rbe", gn_call[0][0])

    def test_files_in_runtime_deps_are_archived_once(self):
        """Verifies the loader is not added to the archive again when runtime_deps lists it."""
        self.mock_run.side_effect = _device_that_extracts
        deps = "./libloader_app.so\napp/cobalt/lib/libcobalt.lz4\n"
        with mock.patch("pathlib.Path.read_text", return_value=deps):
            with mock.patch("sys.argv", ["deploy_rdk.py", "--force-deploy"]):
                deploy_rdk.main()

        tar_args = next(c for c in self.mock_run.call_args_list if "-czvf" in str(c))[0][0]
        self.assertNotIn("libloader_app.so", tar_args)
        self.assertIn("gen/build_info.json", tar_args)

    def test_failed_extraction_stops_the_deployment(self):
        """Verifies the script stops when the device does not extract the archive."""
        def run_cmd_mock(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else str(cmd)
            if "cat /version.txt" in cmd_str:
                return "imagename: RDK_V6\ncustom version: RDK_V6_AH212_20260420\n"
            if "readlink /usr/lib/libloader_app.so" in cmd_str:
                return "/data/out_cobalt/libloader_app.so\n"
            if "tar -xzf" in cmd_str:
                return "tar: can't create hardlink"
            return ""

        self.mock_run.side_effect = run_cmd_mock
        self.mock_exit.side_effect = SystemExit
        with mock.patch.dict(os.environ, {"RDK_HOME": "/mock/rdk/home"}):
            with mock.patch("sys.argv", ["deploy_rdk.py", "--run", "--force-deploy"]):
                with self.assertRaises(SystemExit):
                    deploy_rdk.main()

        self.mock_exit.assert_called_once_with(1)
        self.assertFalse(any("Controller.1.activate" in str(c) for c in self.mock_run.call_args_list))



class TestDeployRdkDeviceDetection(unittest.TestCase):
    """Unit tests for the device auto-detection logic in deploy_rdk script."""

    def setUp(self):
        super().setUp()
        self.mock_run = mock.patch.object(deploy_rdk, "run_command").start()
        def run_cmd_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else str(cmd)
            if "cat /version.txt" in cmd_str:
                return "imagename: RDK_V6\ncustom version: RDK_V6_AH212_20260420\n"
            elif "readlink /usr/lib/libloader_app.so" in cmd_str:
                return "/data/out_cobalt/libloader_app.so\n"
            return "Everything is up-to-date"
        self.mock_run.side_effect = run_cmd_side_effect

        self.mock_sub_run = mock.patch("subprocess.run").start()

        # Mock filesystem
        mock.patch("os.path.exists", side_effect=_exists_except_rdk7_sysroot).start()
        mock.patch("pathlib.Path.exists", return_value=True).start()
        mock.patch("pathlib.Path.read_text", return_value="starboard_level_final_executable_type = \"shared_library\"\n").start()
        mock.patch("pathlib.Path.read_bytes", return_value=b"").start()
        mock.patch("pathlib.Path.write_text").start()
        mock.patch("pathlib.Path.mkdir").start()
        mock.patch("pathlib.Path.unlink").start()
        mock.patch("os.remove").start()
        mock.patch("os.makedirs").start()

        # Ensure RDK_DEVICE_ID is NOT in env
        self.env_patcher = mock.patch.dict(os.environ, {}, clear=True)
        self.env_patcher.start()

        self.mock_exit = mock.patch("sys.exit").start()
        self.mock_exit.side_effect = SystemExit

    def tearDown(self):
        mock.patch.stopall()
        super().tearDown()

    def test_no_devices(self):
        adb_devices_mock = mock.MagicMock(returncode=0, stdout="List of devices attached\n")
        self.mock_sub_run.return_value = adb_devices_mock

        with mock.patch("sys.argv", ["deploy_rdk.py"]):
            with self.assertRaises(SystemExit):
                deploy_rdk.main()

        self.mock_exit.assert_called_once_with(1)

    def test_single_device(self):
        def sub_run_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\nonly_device\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="MODEL_NAME=AH212\n")
            elif "cat /version.txt" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="custom version: RDK_V6_AH212_20260420\n")
            elif "readlink /usr/lib/libloader_app.so" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="/data/out_cobalt/libloader_app.so\n")
            return mock.MagicMock(returncode=1, stdout="")

        self.mock_sub_run.side_effect = sub_run_side_effect

        with mock.patch("sys.argv", ["deploy_rdk.py", "--reset"]):
            deploy_rdk.main()

        reset_call = next(call for call in self.mock_run.call_args_list if "adb" in str(call))
        self.assertIn("only_device", reset_call[0][0])
        self.assertEqual(deploy_rdk.get_model_name("only_device"), "AH212")

    def test_single_device_with_device_properties(self):
        def sub_run_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\nonly_device\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="MODEL_NAME=AH212\nDEVICE_NAME=ignore_this\n")
            elif "cat /version.txt" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="custom version: RDK_V6_AH212_20260420\n")
            elif "readlink /usr/lib/libloader_app.so" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="/data/out_cobalt/libloader_app.so\n")
            return mock.MagicMock(returncode=0, stdout="")

        self.mock_sub_run.side_effect = sub_run_side_effect

        with mock.patch("sys.argv", ["deploy_rdk.py", "--reset"]):
            deploy_rdk.main()

        reset_call = next(call for call in self.mock_run.call_args_list if "adb" in str(call))
        self.assertIn("only_device", reset_call[0][0])
        self.assertEqual(deploy_rdk.get_model_name("only_device"), "AH212")

    def test_multiple_devices_one_with_rdk_properties(self):
        # dev1 and dev2. dev2 has device.properties.
        def sub_run_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\ndev1\tdevice\ndev2\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                if "dev2" in cmd_str:
                    return mock.MagicMock(returncode=0, stdout="MODEL_NAME=AH212\n")
                else:
                    return mock.MagicMock(returncode=1, stdout="")
            elif "cat /version.txt" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="custom version: RDK_V6_AH212_20260420\n")
            elif "readlink /usr/lib/libloader_app.so" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="/data/out_cobalt/libloader_app.so\n")
            return mock.MagicMock(returncode=1, stdout="")

        self.mock_sub_run.side_effect = sub_run_side_effect

        with mock.patch("sys.argv", ["deploy_rdk.py", "--reset"]):
            deploy_rdk.main()

        reset_call = next(call for call in self.mock_run.call_args_list if "adb" in str(call))
        self.assertIn("dev2", reset_call[0][0])

    def test_multiple_devices_multiple_rdk(self):
        # Both are RDK devices (device.properties exists)
        def sub_run_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\ndev1\tdevice\ndev2\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="MODEL_NAME=AH212\n")
            elif "cat /version.txt" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="custom version: RDK_V6_AH212_20260420\n")
            elif "readlink /usr/lib/libloader_app.so" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="/data/out_cobalt/libloader_app.so\n")
            return mock.MagicMock(returncode=1, stdout="")

        self.mock_sub_run.side_effect = sub_run_side_effect

        with mock.patch("sys.argv", ["deploy_rdk.py", "--reset"]):
            deploy_rdk.main()

        reset_call = next(call for call in self.mock_run.call_args_list if "adb" in str(call))
        self.assertIn("dev1", reset_call[0][0])

    def test_multiple_devices_no_rdk(self):
        def sub_run_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\ndev1\tdevice\ndev2\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                return mock.MagicMock(returncode=1, stdout="")
            return mock.MagicMock(returncode=1, stdout="")

        self.mock_sub_run.side_effect = sub_run_side_effect

        with mock.patch("sys.argv", ["deploy_rdk.py"]):
            with self.assertRaises(SystemExit):
                deploy_rdk.main()

        self.mock_exit.assert_called_once_with(1)

    @mock.patch("time.sleep")
    def test_switch_cobalt_version_and_reboot(self, mock_sleep):
        def sub_run_mock(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\nonly_device\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="MODEL_NAME=AH212\n")
            return mock.MagicMock(returncode=0, stdout="")

        self.mock_sub_run.side_effect = sub_run_mock

        def run_cmd_mock(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else str(cmd)
            if "cat /version.txt" in cmd_str:
                return "imagename: RDK_V6\ncustom version: RDK_V6_AH212_20260420\n"
            elif "readlink /usr/lib/libloader_app.so" in cmd_str:
                return "/usr/lib/libloader_app_c25.so\n"
            elif "echo ok" in cmd_str:
                return "ok\n"
            elif "tar -xzf" in cmd_str:
                return deploy_rdk.EXTRACTED_MARKER
            return "Everything is up-to-date"

        self.mock_run.side_effect = run_cmd_mock

        with mock.patch.dict(os.environ, {"RDK_HOME": "/mock/rdk/home"}):
            with mock.patch("sys.argv", ["deploy_rdk.py", "--force-deploy"]):
                deploy_rdk.main()

        # Check that chCobalt custom_cobalt, reboot, and echo ok were called
        run_calls = [str(call) for call in self.mock_run.call_args_list]
        self.assertTrue(any("chCobalt custom_cobalt" in call for call in run_calls))
        reboot_call = next(c for c in self.mock_run.call_args_list if "reboot" in str(c[0][0]))
        self.assertEqual(reboot_call[0][0][-1], "/sbin/reboot")
        self.assertTrue(any("echo ok" in call for call in run_calls))
        
        # Check that sleep was called to wait for reboot
        mock_sleep.assert_any_call(30)

    def test_software_version_too_old(self):
        def sub_run_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\nonly_device\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="MODEL_NAME=AH212\n")
            elif "cat /version.txt" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="custom version: RDK_V6_AH212_20251218\n")
            return mock.MagicMock(returncode=1, stdout="")

        self.mock_sub_run.side_effect = sub_run_side_effect
        self.mock_run.side_effect = None
        self.mock_run.return_value = "imagename: RDK_V6\ncustom version: RDK_V6_AH212_20251218\n"

        with mock.patch("sys.argv", ["deploy_rdk.py"]):
            with self.assertRaises(SystemExit):
                deploy_rdk.main()

        self.mock_exit.assert_called_once_with(1)

    def test_software_version_invalid_format(self):
        def sub_run_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\nonly_device\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="MODEL_NAME=AH212\n")
            elif "cat /version.txt" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="custom version: RDK_V6_AH212_20269999\n")
            return mock.MagicMock(returncode=1, stdout="")

        self.mock_sub_run.side_effect = sub_run_side_effect
        self.mock_run.side_effect = None
        self.mock_run.return_value = "imagename: RDK_V6\ncustom version: RDK_V6_AH212_20269999\n"

        with mock.patch("sys.argv", ["deploy_rdk.py"]):
            with self.assertRaises(SystemExit):
                deploy_rdk.main()

        self.mock_exit.assert_called_once_with(1)

    def test_adb_devices_fails(self):
        self.mock_sub_run.side_effect = subprocess.CalledProcessError(1, "adb devices")

        with mock.patch("sys.argv", ["deploy_rdk.py"]):
            with self.assertRaises(SystemExit):
                deploy_rdk.main()

        self.mock_exit.assert_called_once_with(1)




    @mock.patch("tempfile.TemporaryDirectory")
    def test_setup_toolchain_uses_temporary_directory(self, mock_temp_dir):
        mock_temp_dir.return_value.__enter__.return_value = "/tmp/mock_dir"
        with mock.patch.dict(os.environ, {"RDK_HOME": "/mock/rdk/home"}):
            with mock.patch.object(deploy_rdk, "find_toolchain", return_value=None), \
                 mock.patch.object(deploy_rdk, "is_toolchain_installed", return_value=False), \
                 mock.patch.object(deploy_rdk, "get_toolchain_rdk_version", side_effect=[6, 7]), \
                 mock.patch("sys.argv", ["deploy_rdk.py", "--setup-toolchain"]):
                deploy_rdk.main()
        mock_temp_dir.assert_called_once()

    def test_logs_streaming_handles_keyboard_interrupt(self):
        self.mock_run.side_effect = KeyboardInterrupt
        def sub_run_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else cmd
            if "adb devices" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="List of devices attached\nonly_device\tdevice\n")
            elif "cat /etc/device.properties" in cmd_str:
                return mock.MagicMock(returncode=0, stdout="MODEL_NAME=AH212\n")
            return mock.MagicMock(returncode=0, stdout="")
        self.mock_sub_run.side_effect = sub_run_side_effect

        with mock.patch("sys.argv", ["deploy_rdk.py", "--logs"]):
            try:
                deploy_rdk.main()
            except KeyboardInterrupt:
                self.fail("KeyboardInterrupt was not caught by deploy_rdk --logs")


class TestDeployRdkVersions(unittest.TestCase):
    """Unit tests for RDK version detection and the per-version toolchains."""

    RDK6_HOME = "/mock/rdk6"
    RDK7_HOME = "/mock/rdk7"

    def setUp(self):
        super().setUp()
        self.device_version = "RDK_V7_AH212_20261110"
        self.runtime_deps = "./libloader_app.so\napp/cobalt/lib/libcobalt.lz4\n"
        # The contents of the built loader.
        self.loader = b"\x7fELF GLIBC_2.4 GLIBC_2.30"
        # RDK_HOME as seen by each configure and build command.
        self.build_rdk_homes = []
        # The RDK versions whose toolchain installer fails.
        self.failing_installers = set()
        self.mock_run = mock.patch.object(deploy_rdk, "run_command").start()
        def run_cmd_side_effect(cmd, *args, **kwargs):
            cmd_str = " ".join(cmd) if isinstance(cmd, list) else str(cmd)
            if "gn.py" in cmd_str or "autoninja" in cmd_str:
                self.build_rdk_homes.append(os.environ.get("RDK_HOME"))
            if cmd[0] == "sh":
                # A toolchain installer extracts its toolchain to the -d
                # directory, also when it fails afterwards.
                rdk_home = cmd[cmd.index("-d") + 1]
                for rdk_version, settings in deploy_rdk.RDK_VERSIONS.items():
                    if f"installer_{rdk_version}.sh" in cmd[1]:
                        self.sysroots.update({f"{rdk_home}/sysroots", f"{rdk_home}/sysroots/{settings['sysroot']}"})
                        if rdk_version in self.failing_installers:
                            raise SystemExit(1)
            if "cat /version.txt" in cmd_str:
                return f"imagename: test\ncustom version: {self.device_version}\n"
            elif "readlink /usr/lib/libloader_app.so" in cmd_str:
                return "/data/out_cobalt/libloader_app.so\n"
            elif "tar -xzf" in cmd_str:
                return deploy_rdk.EXTRACTED_MARKER
            return ""
        self.mock_run.side_effect = run_cmd_side_effect

        # The only toolchains are an RDK 6 one and an RDK 7 one.
        self.sysroots = {
            f"{self.RDK6_HOME}/sysroots",
            f"{self.RDK6_HOME}/sysroots/aarch64-rdk-linux",
            f"{self.RDK7_HOME}/sysroots",
            f"{self.RDK7_HOME}/sysroots/armv8a-rdk-linux",
        }
        def path_exists(path):
            path = str(path)
            if path.startswith("/mock/home/rdk/") and "sysroots" not in path:
                return any(s.startswith(f"{path}/") for s in self.sysroots)
            return "sysroots" not in path or path in self.sysroots
        mock.patch("os.path.exists", side_effect=path_exists).start()
        def rmtree(path, **kwargs):
            self.sysroots = {s for s in self.sysroots if not s.startswith(f"{path}/")}
        self.mock_rmtree = mock.patch("shutil.rmtree", side_effect=rmtree).start()

        mock.patch("subprocess.run").start()
        mock.patch("time.sleep").start()
        mock.patch("pathlib.Path.exists", return_value=True).start()
        mock.patch("pathlib.Path.read_text", side_effect=lambda *args, **kwargs: self.runtime_deps).start()
        mock.patch("pathlib.Path.read_bytes", side_effect=lambda *args, **kwargs: self.loader).start()
        mock.patch("pathlib.Path.unlink").start()
        self.mock_exit = mock.patch("sys.exit", side_effect=SystemExit).start()

        env = {"RDK_HOME": self.RDK6_HOME, "RDK7_HOME": self.RDK7_HOME, "HOME": "/mock/home"}
        mock.patch.dict(os.environ, env, clear=True).start()

    def tearDown(self):
        mock.patch.stopall()
        super().tearDown()

    def _run_main(self, *args):
        with mock.patch("sys.argv", ["deploy_rdk.py", "--device-id", "test_device", *args]):
            deploy_rdk.main()

    def _find_call(self, text):
        return next((c for c in self.mock_run.call_args_list if text in str(c[0][0])), None)

    def test_rdk7_device_builds_with_rdk7_toolchain(self):
        """Verifies an RDK 7 device is built for with the RDK 7 toolchain, in its own directory."""
        self._run_main("--force-deploy")

        gn_call = self._find_call("gn.py")
        self.assertIn("out/evergreen-arm-hardfp-rdk7_qa", gn_call[0][0])
        self.assertEqual(self.build_rdk_homes, [self.RDK7_HOME, self.RDK7_HOME])
        self.mock_exit.assert_not_called()

    def test_rdk6_device_builds_with_rdk6_toolchain(self):
        """Verifies an RDK 6 device is built for with the RDK 6 toolchain."""
        self.device_version = "RDK_V6_AH212_20260825"
        self._run_main("--force-deploy")

        gn_call = self._find_call("gn.py")
        self.assertIn("out/evergreen-arm-hardfp-rdk_qa", gn_call[0][0])
        self.assertEqual(self.build_rdk_homes, [self.RDK6_HOME, self.RDK6_HOME])
        self.mock_exit.assert_not_called()

    def test_rdk7_toolchain_in_rdk_home(self):
        """Verifies RDK_HOME is used for an RDK 7 device when it holds an RDK 7 toolchain."""
        with mock.patch.dict(os.environ, {"RDK_HOME": self.RDK7_HOME, "HOME": "/mock/home"}, clear=True):
            self._run_main("--force-deploy")

        self.assertEqual(self.build_rdk_homes, [self.RDK7_HOME, self.RDK7_HOME])
        self.mock_exit.assert_not_called()

    def test_missing_rdk7_toolchain_stops_before_building(self):
        """Verifies an RDK 7 device is not built for with an RDK 6 toolchain."""
        with mock.patch.dict(os.environ, {"RDK_HOME": self.RDK6_HOME, "HOME": "/mock/home"}, clear=True):
            with self.assertRaises(SystemExit):
                self._run_main("--force-deploy")

        self.mock_exit.assert_called_once_with(1)
        self.assertIsNone(self._find_call("gn.py"))
        self.assertIsNone(self._find_call("autoninja"))

    def test_rdk6_device_rejects_rdk7_toolchain_with_rdk6_link(self):
        """Verifies an RDK 7 toolchain with a link named after the RDK 6 sysroot is not used for RDK 6."""
        self.device_version = "RDK_V6_AH212_20260825"
        self.sysroots.add(f"{self.RDK7_HOME}/sysroots/aarch64-rdk-linux")
        with mock.patch.dict(os.environ, {"RDK_HOME": self.RDK7_HOME, "HOME": "/mock/home"}, clear=True):
            with self.assertRaises(SystemExit):
                self._run_main("--force-deploy")

        self.mock_exit.assert_called_once_with(1)
        self.assertIsNone(self._find_call("gn.py"))

    def _installer_calls(self):
        return [c for c in self.mock_run.call_args_list if c[0][0][0] == "sh"]

    def test_setup_toolchain_installs_both_toolchains(self):
        """Verifies --setup-toolchain installs both toolchains where they are looked for, without any variable."""
        with mock.patch.dict(os.environ, {"HOME": "/mock/home", "LD_LIBRARY_PATH": "/mock/lib"}, clear=True):
            self._run_main("--setup-toolchain")
            self.assertEqual(deploy_rdk.find_toolchain(6), "/mock/home/rdk/toolchain_v6")
            self.assertEqual(deploy_rdk.find_toolchain(7), "/mock/home/rdk/toolchain_v7")

        self.assertIsNotNone(self._find_call("20250521_rdk-glibc-x86_64-arm-toolchain-2.0.sh"))
        self.assertIsNotNone(self._find_call("20261208_rdk-glibc-x86_64-arm-toolchain-2.0.sh"))
        rdk6_call, rdk7_call = self._installer_calls()
        self.assertEqual(rdk6_call[0][0][2:], ["-d", "/mock/home/rdk/toolchain_v6", "-y"])
        self.assertEqual(rdk7_call[0][0][2:], ["-d", "/mock/home/rdk/toolchain_v7", "-y"])
        self.assertNotIn("LD_LIBRARY_PATH", rdk6_call[1]["env"])
        self.mock_exit.assert_not_called()

    def test_setup_toolchain_expands_home_in_variables(self):
        """Verifies a ~ in RDK7_HOME is expanded the way the installer expands it."""
        env = {"HOME": "/mock/home", "RDK_HOME": self.RDK6_HOME, "RDK7_HOME": "~/rdk/custom"}
        with mock.patch.dict(os.environ, env, clear=True):
            self._run_main("--setup-toolchain")
            self.assertEqual(deploy_rdk.find_toolchain(7), "/mock/home/rdk/custom")

        self.mock_exit.assert_not_called()

    def test_setup_toolchain_leaves_variable_with_other_toolchain_alone(self):
        """Verifies the RDK 6 toolchain goes to its default directory when RDK_HOME holds an RDK 7 toolchain."""
        with mock.patch.dict(os.environ, {"HOME": "/mock/home", "RDK_HOME": self.RDK7_HOME}, clear=True):
            self._run_main("--setup-toolchain")

        rdk6_call, = self._installer_calls()
        self.assertEqual(rdk6_call[0][0][2:], ["-d", "/mock/home/rdk/toolchain_v6", "-y"])
        self.mock_exit.assert_not_called()

    def test_setup_toolchain_does_not_install_over_another_toolchain(self):
        """Verifies --setup-toolchain fails when the default directory holds another toolchain."""
        self.sysroots.update({"/mock/home/rdk/toolchain_v7/sysroots", "/mock/home/rdk/toolchain_v7/sysroots/aarch64-rdk-linux"})
        with mock.patch.dict(os.environ, {"HOME": "/mock/home", "RDK_HOME": self.RDK6_HOME}, clear=True):
            with self.assertRaises(SystemExit):
                self._run_main("--setup-toolchain")

        self.assertEqual(self._installer_calls(), [])
        self.mock_exit.assert_called_once_with(1)

    def test_setup_toolchain_skips_installed_toolchains(self):
        """Verifies --setup-toolchain leaves the toolchains that are already installed alone."""
        self._run_main("--setup-toolchain")

        self.assertEqual(self._installer_calls(), [])
        self.mock_exit.assert_not_called()

    def test_setup_toolchain_installs_the_other_toolchain_when_one_fails(self):
        """Verifies a failed installation is removed, and reported after the other toolchain is installed."""
        self.failing_installers = {6}
        with mock.patch.dict(os.environ, {"HOME": "/mock/home"}, clear=True):
            with self.assertRaises(SystemExit):
                self._run_main("--setup-toolchain")
            self.assertIsNone(deploy_rdk.find_toolchain(6))
            self.assertEqual(deploy_rdk.find_toolchain(7), "/mock/home/rdk/toolchain_v7")

        self.assertEqual(len(self._installer_calls()), 2)
        self.mock_rmtree.assert_called_once_with("/mock/home/rdk/toolchain_v6", ignore_errors=True)
        self.mock_exit.assert_called_once_with(1)

    def test_setup_toolchain_fails_when_no_toolchain_installs(self):
        """Verifies --setup-toolchain fails when neither toolchain can be installed."""
        self.failing_installers = {6, 7}
        with mock.patch.dict(os.environ, {"HOME": "/mock/home"}, clear=True):
            with self.assertRaises(SystemExit):
                self._run_main("--setup-toolchain")

        self.assertEqual(len(self._installer_calls()), 2)
        self.mock_exit.assert_called_once_with(1)

    def test_toolchain_rdk_version(self):
        """Verifies the toolchain version is read from its sysroot directory."""
        self.assertEqual(deploy_rdk.get_toolchain_rdk_version(self.RDK6_HOME), 6)
        self.assertEqual(deploy_rdk.get_toolchain_rdk_version(self.RDK7_HOME), 7)
        self.assertIsNone(deploy_rdk.get_toolchain_rdk_version("/mock/empty"))
        self.assertIsNone(deploy_rdk.get_toolchain_rdk_version(None))

        self.sysroots.add(f"{self.RDK7_HOME}/sysroots/aarch64-rdk-linux")
        self.assertEqual(deploy_rdk.get_toolchain_rdk_version(self.RDK7_HOME), 7)

    def test_software_version_returns_rdk_version(self):
        """Verifies the RDK version is read from the device."""
        self.assertEqual(deploy_rdk.assert_software_version("test_device", None), 7)
        self.device_version = "RDK_V6_AH212_20260825"
        self.assertEqual(deploy_rdk.assert_software_version("test_device", None), 6)
        self.mock_exit.assert_not_called()

    def test_rdk7_software_version_too_old(self):
        """Verifies RDK 7 has its own minimum system software version."""
        self.device_version = "RDK_V7_AH212_20261104"
        with self.assertRaises(SystemExit):
            deploy_rdk.assert_software_version("test_device", None)
        self.mock_exit.assert_called_once_with(1)

    def test_unsupported_rdk_version(self):
        """Verifies an unknown RDK version is rejected."""
        self.device_version = "RDK_V9_AH212_20270101"
        with self.assertRaises(SystemExit):
            deploy_rdk.assert_software_version("test_device", None)
        self.mock_exit.assert_called_once_with(1)

    def test_tests_use_runtime_dir_of_rdk_version(self):
        """Verifies tests look for the Wayland socket where each RDK version creates it."""
        with mock.patch("pathlib.Path.exists", return_value=False):
            deploy_rdk.launch_on_device("test_device", None, "/data/test", "nplb", rdk_version=7)
            self.assertIsNotNone(self._find_call("XDG_RUNTIME_DIR=/tmp WAYLAND_DISPLAY=test-0"))

            self.mock_run.reset_mock()
            deploy_rdk.launch_on_device("test_device", None, "/data/test", "nplb", rdk_version=6)
            self.assertIsNotNone(self._find_call("XDG_RUNTIME_DIR=/run WAYLAND_DISPLAY=test-0"))

    def test_tests_default_the_time_zone(self):
        """Verifies a test run sets TZ only when the device has no time zone."""
        with mock.patch("pathlib.Path.exists", return_value=False):
            deploy_rdk.launch_on_device("test_device", None, "/data/test", "nplb", rdk_version=7)
        launch_cmd = self._find_call("nplb_loader.py")[0][0][-1]
        self.assertIn(r"if [ ! -e /etc/localtime ]; then export TZ=\${TZ:-UTC}; fi", launch_cmd)

    def test_tests_remove_storage_test_leftover(self):
        """Verifies a test run removes the file a failed StorageTest leaves behind, before and after the tests."""
        with mock.patch("pathlib.Path.exists", return_value=False):
            deploy_rdk.launch_on_device("test_device", None, "/data/test", "nplb", rdk_version=7)
        launch_cmd = self._find_call("nplb_loader.py")[0][0][-1]
        cleanup = f"rm -f {deploy_rdk.STORAGE_TEST_LEFTOVER}"
        self.assertLess(launch_cmd.index(cleanup), launch_cmd.index("./nplb_loader.py"))
        self.assertIn(rf"; rc=\$?; {cleanup}; (exit \$rc); }} && rdkDisplay remove", launch_cmd)

    def test_build_for_newer_rdk_version_is_not_deployed(self):
        """Verifies an RDK 7 build is not pushed to an RDK 6 device."""
        self.device_version = "RDK_V6_AH212_20260825"
        self.loader = b"\x7fELF GLIBC_2.4 GLIBC_2.34 GLIBCXX_3.4.29"
        with self.assertRaises(SystemExit):
            self._run_main("--skip-build", "--force-deploy")

        self.mock_exit.assert_called_once_with(1)
        self.assertIsNone(self._find_call("-czvf"))
        self.assertIsNone(self._find_call("push"))

    def test_build_for_older_rdk_version_is_deployed(self):
        """Verifies an RDK 6 build, which also runs on RDK 7, is pushed to an RDK 7 device."""
        self._run_main("--skip-build", "--force-deploy")

        self.assertIsNotNone(self._find_call("push"))
        self.mock_exit.assert_not_called()

    def test_build_rdk_version(self):
        """Verifies the RDK version of a build is read from the glibc symbols it needs."""
        binary = deploy_rdk.Path("out/libloader_app.so")
        self.assertEqual(deploy_rdk.get_build_rdk_version(binary), 6)
        self.loader = b"\x7fELF GLIBC_2.4 GLIBC_2.34"
        self.assertEqual(deploy_rdk.get_build_rdk_version(binary), 7)

    def test_only_lib_is_not_checked_against_the_device(self):
        """Verifies --only-lib, whose library is the same for every RDK version, skips the check."""
        self.device_version = "RDK_V6_AH212_20260825"
        self.loader = b"\x7fELF GLIBC_2.34"
        self._run_main("--only-lib", "--skip-build", "--force-deploy")

        self.assertIsNotNone(self._find_call("libcobalt.lz4"))
        self.mock_exit.assert_not_called()


class TestRemoveDuplicateSbArgs(unittest.TestCase):
    """Unit tests for remove_duplicate_sb_args function."""

    def test_inline_key_value(self):
        """Verifies deduplication of --key=value flags."""
        sb_args = ["--url=https://old.com", "--v=1"]
        new_args = ["--url=https://new.com"]
        result = deploy_rdk.remove_duplicate_sb_args(sb_args, new_args)
        self.assertEqual(result, ["--v=1", "--url=https://new.com"])

    def test_valueless_boolean_flag(self):
        """Verifies deduplication of valueless/boolean flags."""
        sb_args = ["--enable-heap-profiling", "--v=1"]
        new_args = ["--enable-heap-profiling"]
        result = deploy_rdk.remove_duplicate_sb_args(sb_args, new_args)
        self.assertEqual(result, ["--v=1", "--enable-heap-profiling"])

    def test_combined_inline_and_boolean_flags(self):
        """Verifies deduplication when inline and boolean flags are present and overridden."""
        sb_args = [
            "--foo=old_inline",
            "--bar",
            "--keep=123",
        ]
        new_args = [
            "--foo=new_inline",
            "--bar",
        ]
        result = deploy_rdk.remove_duplicate_sb_args(sb_args, new_args)
        expected = [
            "--keep=123",
            "--foo=new_inline",
            "--bar",
        ]
        self.assertEqual(result, expected)

    def test_double_dash_separator(self):
        """Verifies that the double-dash separator '--' is not treated as a flag key and filtered out."""
        sb_args = ["--v=1", "--", "positional_arg"]
        new_args = ["--v=2"]
        result = deploy_rdk.remove_duplicate_sb_args(sb_args, new_args)
        self.assertEqual(result, ["--", "positional_arg", "--v=2"])

    def test_positional_param_rejection(self):
        """Verifies parse_args fails when positional arguments are passed to --param."""
        argv = ["deploy_rdk.py", "--param", "www.youtube.com/tv"]
        with mock.patch("sys.argv", argv):
            with mock.patch("sys.exit") as mock_exit:
                deploy_rdk.parse_args()
                mock_exit.assert_called_once_with(1)

    def test_valid_param_flags(self):
        """Verifies parse_args succeeds when valid -- flags are passed to --param."""
        argv = ["deploy_rdk.py", "--param", "--url=www.youtube.com/tv", "--enable-heap-profiling"]
        with mock.patch("sys.argv", argv):
            args = deploy_rdk.parse_args()
            self.assertEqual(args.param, ["--url=www.youtube.com/tv", "--enable-heap-profiling"])

    def test_user_override_replaces_script_args(self):
        """Verifies user override flags in --param replace script-added flags if keys collide."""
        script_args = ["--remote-debugging-port=9222"]
        user_override_args = ["--remote-debugging-port=9999"]
        override_args = deploy_rdk.remove_duplicate_sb_args(script_args, user_override_args)
        self.assertEqual(override_args, ["--remote-debugging-port=9999"])

    def test_three_arg_precedence(self):
        """Verifies remove_duplicate_sb_args correctly deduplicates across all 3 argument sources."""
        cobalt_json_args = ["--v=1", "--remote-debugging-port=8080", "--url=https://old.com"]
        script_args = ["--remote-debugging-port=9222"]
        user_override_args = ["--remote-debugging-port=9999", "--enable-heap-profiling"]

        result = deploy_rdk.remove_duplicate_sb_args(
            cobalt_json_args, script_args, user_override_args
        )
        self.assertEqual(
            result,
            ["--v=1", "--url=https://old.com", "--remote-debugging-port=9999", "--enable-heap-profiling"]
        )


if __name__ == "__main__":
    unittest.main()
