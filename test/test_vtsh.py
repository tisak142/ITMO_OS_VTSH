"""Integration tests: commands go to VTSH itself, never through Bash."""
import os
from pathlib import Path
import pty
import select
import signal
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
BIN = Path(os.environ.get("VTSH_BIN", ROOT / "build/bin/vtsh")).resolve()


class VtshTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not BIN.is_file():
            raise RuntimeError(f"Build VTSH first: {BIN}")

    def run_shell(self, commands, *, code=0, cwd=None, env=None):
        result = subprocess.run(
            [str(BIN)], input=commands, text=True, capture_output=True,
            cwd=cwd, env=env, timeout=5,
        )
        self.assertEqual(result.returncode, code, result)
        return result

    def check_output(self, commands, expected, **kwargs):
        result = self.run_shell(commands, **kwargs)
        self.assertEqual(result.stdout, expected)
        self.assertEqual(result.stderr, "")

    def test_empty_input_and_eof(self):
        self.check_output("", "")
        self.check_output("\n \t\n", "")

    def test_absolute_path_and_arguments(self):
        self.check_output("/bin/echo hello world\n", "hello world\n")
        self.check_output("/bin/echo\n", "\n")

    def test_whitespace_and_no_final_newline(self):
        self.check_output("  /bin/echo \t hello  world  ", "hello world\n")

    def test_many_arguments(self):
        words = [f"arg{i}" for i in range(1000)]
        self.check_output("/bin/echo " + " ".join(words) + "\n", " ".join(words) + "\n")

    def test_long_line(self):
        word = "a" * 20000
        self.check_output("/bin/echo " + word + "\n", word + "\n")

    def test_many_commands(self):
        self.check_output(" ; ".join(["true"] * 40 + ["echo done"]) + "\n", "done\n")

    def test_environment(self):
        env = dict(os.environ, VTSH_TEST_VAR="value-from-parent")
        self.check_output("printenv VTSH_TEST_VAR\n", "value-from-parent\n", env=env)

    def test_path_search(self):
        self.check_output("echo by-name\n", "by-name\n")
        with tempfile.TemporaryDirectory() as tmp:
            program = Path(tmp) / "vtsh-test-echo"
            program.symlink_to("/bin/echo")
            self.check_output("vtsh-test-echo found\n", "found\n", env=dict(os.environ, PATH=tmp))
            self.check_output("vtsh-test-echo local\n", "local\n", cwd=tmp, env=dict(os.environ, PATH=":"))
            self.check_output("./vtsh-test-echo relative\n", "relative\n", cwd=tmp)

    def test_missing_command(self):
        for name in ("/no/such/vtsh-program", "vtsh-no-such-program-12345"):
            with self.subTest(name=name):
                result = self.run_shell(name + "\n", code=127)
                self.assertIn(name, result.stderr)
                self.assertEqual(result.stdout, "")
                result = self.run_shell(name + "\necho alive\n")
                self.assertEqual(result.stdout, "alive\n")

    def test_non_executable(self):
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / "not-executable"
            file.write_text("echo should-not-run\n")
            file.chmod(0o644)
            result = self.run_shell(f"{file}\n", code=126)
            self.assertIn(str(file), result.stderr)
            result = self.run_shell("not-executable\n", code=126, env=dict(os.environ, PATH=tmp))
            self.assertIn("not-executable", result.stderr)

    def test_no_implicit_system_shell(self):
        with tempfile.TemporaryDirectory() as tmp:
            file = Path(tmp) / "plain-text"
            file.write_text("echo must-not-run\n")
            file.chmod(0o755)
            result = self.run_shell("plain-text\n", code=126, env=dict(os.environ, PATH=tmp))
            self.assertEqual(result.stdout, "")
            self.assertIn("plain-text", result.stderr)

    def test_statuses(self):
        self.check_output("true\n", "", code=0)
        self.check_output("false\n", "", code=1)
        self.check_output(f"{sys.executable} -c __import__('sys').exit(42)\n", "", code=42)
        self.check_output("false\n\n", "", code=1)

    def test_semicolon(self):
        self.check_output("echo one ; echo two\nfalse ; echo three\n", "one\ntwo\nthree\n")
        self.check_output("true ; false\n", "", code=1)

    def test_and_success(self):
        self.check_output("true && echo yes\n", "yes\n")

    def test_and_failure(self):
        self.check_output("false && echo no\n", "", code=1)

    def test_or_success(self):
        self.check_output("true || echo no\n", "")

    def test_or_failure(self):
        self.check_output("false || echo fallback\n", "fallback\n")

    def test_long_and_or_chains(self):
        self.check_output("true && echo recovered && false\n", "recovered\n", code=1)
        self.check_output("false ; echo no ; echo yes\n", "no\nyes\n")
        self.check_output("false || false || echo recovered\n", "recovered\n")

    def test_mixed_chains_keep_last_executed_status(self):
        self.check_output("false && echo no || echo recovered && echo yes\n", "recovered\nyes\n")
        self.check_output("true || echo no && echo yes\n", "yes\n")
        self.check_output("false && true && echo no\n", "", code=1)
        self.check_output("true || false || echo no\n", "")
        self.check_output("false && echo no ; echo always\n", "always\n")

    def test_skipped_command_has_no_side_effect(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.check_output("false && touch unexpected || echo ok\ntrue || touch unexpected\n", "ok\n", cwd=tmp)
            self.assertFalse((Path(tmp) / "unexpected").exists())

    def test_adjacent_operators(self):
        self.check_output("echo one;false||echo two&&echo three\n", "one\ntwo\nthree\n")

    def test_syntax_errors_do_not_execute_partial_plan(self):
        invalid = ["&& echo x", "echo x &&", "echo x ;", "echo x || ; echo y",
                   "echo x &&& echo y", "echo x | wc", "sleep 0 &", "echo x > file", ";", "echo x ;; echo y"]
        for line in invalid:
            with self.subTest(line=line):
                result = self.run_shell(line + "\n", code=2)
                self.assertEqual(result.stdout, "")
                self.assertIn("syntax error", result.stderr)
                result = self.run_shell(line + "\necho alive\n")
                self.assertEqual(result.stdout, "alive\n")
                self.assertIn("syntax error", result.stderr)

    def test_nul_byte(self):
        result = self.run_shell("echo bad\0suffix\necho alive\n")
        self.assertEqual(result.stdout, "alive\n")
        self.assertIn("syntax error", result.stderr)

    def test_cd_changes_parent_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.check_output(f"cd {tmp} && /bin/pwd\n/bin/pwd\n", f"{tmp}\n{tmp}\n")
            self.check_output("cd / ; cd tmp && /bin/pwd\n", "/tmp\n")

    def test_cd_home_and_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.check_output("cd && pwd\n", f"{tmp}\n", env=dict(os.environ, HOME=tmp))
            result = self.run_shell("cd /no/such/vtsh-directory && echo no || echo fallback\n")
            self.assertEqual(result.stdout, "fallback\n")
            self.assertIn("cd", result.stderr)
            result = self.run_shell("cd / /tmp\n", code=2)
            self.assertIn("cd", result.stderr)
            env = dict(os.environ)
            env.pop("HOME", None)
            result = self.run_shell("cd\n", code=1, env=env)
            self.assertIn("HOME", result.stderr)

    def test_exit(self):
        self.check_output("exit\necho no\n", "")
        self.check_output("exit 7 ; echo no\n", "", code=7)
        self.check_output("false\nexit\n", "", code=1)
        self.check_output("false && exit 9 || echo alive\n", "alive\n")
        self.check_output("true || exit 9 ; echo alive\n", "alive\n")
        result = self.run_shell("exit nonsense\necho alive\n")
        self.assertEqual(result.stdout, "alive\n")
        self.assertIn("exit", result.stderr)
        result = self.run_shell("exit 256\n", code=2)
        self.assertIn("exit", result.stderr)

    def test_signal_status(self):
        command = f"{sys.executable} -c __import__('os').kill(__import__('os').getpid(),15)"
        self.check_output(command + "\n", "", code=128 + signal.SIGTERM)
        self.check_output(command + " && echo no || echo fallback\n", "fallback\n")

    def test_child_inherits_stdin(self):
        # The child reads one byte; VTSH must not have buffered it in advance.
        command = f"{sys.executable} -c print(__import__('os').read(0,1).decode())\n"
        self.check_output(command + "Zecho next\n", "Z\nnext\n")

    def test_interactive_prompt_and_ctrl_d(self):
        master, slave = pty.openpty()
        process = None
        try:
            process = subprocess.Popen([str(BIN)], stdin=slave, stdout=slave, stderr=slave)
            os.close(slave)
            slave = None
            output = b""
            deadline = time.monotonic() + 5
            while b"vtsh> " not in output and time.monotonic() < deadline:
                if select.select([master], [], [], 0.1)[0]:
                    output += os.read(master, 4096)
            self.assertIn(b"vtsh> ", output)
            os.write(master, b"\x04")
            self.assertEqual(process.wait(timeout=5), 0)
        finally:
            if process is not None and process.poll() is None:
                process.kill()
                process.wait()
            if slave is not None:
                os.close(slave)
            os.close(master)


if __name__ == "__main__":
    unittest.main()
