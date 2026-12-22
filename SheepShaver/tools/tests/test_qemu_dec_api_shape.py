# SPDX-License-Identifier: MIT
"""Registered offline DEC API-study controls. Never launch QEMU."""
import importlib.util
from pathlib import Path
import unittest

def load_tests(loader, tests, pattern):
    path=Path(__file__).parents[1]/'experimental/wp4-dec-api-shape/test_contract.py'
    spec=importlib.util.spec_from_file_location(__name__,path)
    module=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return loader.loadTestsFromModule(module)

if __name__=='__main__':unittest.main()
