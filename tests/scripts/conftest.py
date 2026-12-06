"""Loaded by pytest before the tests here, so a pytest run leaves no __pycache__ next to the scripts (CTest runs them
with `python -B`). Python writes this file's own bytecode before running it, so that folder is deleted at the end."""

import os
import shutil
import sys

sys.dont_write_bytecode = True


def pytest_sessionfinish(session, exitstatus):
    shutil.rmtree(os.path.join(os.path.dirname(os.path.abspath(__file__)), "__pycache__"), ignore_errors=True)
