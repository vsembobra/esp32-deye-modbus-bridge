"""PlatformIO pre-script: compile the firmware version into the application."""
import subprocess

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)


def describe():
    try:
        return subprocess.run(["git", "describe", "--tags", "--always", "--dirty"],
                              cwd=env.subst("$PROJECT_DIR"), capture_output=True, text=True,  # noqa: F821
                              check=True, timeout=10).stdout.strip() or "dev"
    except (OSError, subprocess.SubprocessError):
        return "dev"


env.Append(CPPDEFINES=[("FW_VERSION", env.StringifyMacro(describe()))])  # noqa: F821
