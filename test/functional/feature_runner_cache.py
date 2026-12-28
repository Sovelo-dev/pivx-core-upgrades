#!/usr/bin/env python3
# Original review test. MIT licence.
import io
import os
import subprocess
import sys
import tempfile
import threading
import time
from unittest.mock import patch

import test_runner as runner


def check(mode, error, statuses):
    calls = []
    initial = set(threading.enumerate())
    data = io.BytesIO()
    stream = io.TextIOWrapper(data, encoding='utf8', write_through=True)
    line = b'- Creating cache in progress...\n'

    def build(cmd):
        if cmd[0] == 'pidof':
            raise FileNotFoundError()
        assert cmd[0].endswith('/create_cache.py')
        calls.append(cmd)
        assert data.getvalue() == (line if mode == 'rewrite' else b'')
        if error:
            raise error
        return b''

    start = time.monotonic()
    with tempfile.TemporaryDirectory() as root, patch.dict(os.environ), \
            patch.object(sys, 'stdout', stream), patch.object(subprocess, 'check_output', build), \
            patch.object(runner, 'TestHandler') as jobs:
        jobs.return_value.get_next.side_effect = [
            (runner.TestResult(name, status, 0), '', '', '') for name, status in zip(('a','b'), statuses)]
        try:
            runner.run_tests(['a','b'], root, root, '', root, jobs=2, keep_cache=mode)
        except SystemExit as result:
            assert error is None and result.code == ('Failed' in statuses)
            for status in statuses:
                assert status.encode() in data.getvalue()
        except (KeyboardInterrupt, subprocess.CalledProcessError, FileNotFoundError) as result:
            assert result is error
            jobs.assert_not_called()
            if isinstance(error, subprocess.CalledProcessError):
                assert data.getvalue().endswith(error.output)
        else:
            raise AssertionError('runner returned')
        assert len(calls) == int(mode != 'skip')
        assert data.getvalue().count(line) == int(mode == 'rewrite')
    leftover = set(threading.enumerate()) - initial
    for thread in leftover:
        if isinstance(thread, threading.Timer):
            thread.cancel()
            thread.join()
    assert not leftover, leftover
    assert time.monotonic() - start < 10
    print('passed', mode, type(error).__name__, statuses)


if __name__ == '__main__':
    for fault in (subprocess.CalledProcessError(9, 'cache', output=b'bad cache'), FileNotFoundError(), KeyboardInterrupt()):
        check('rewrite', fault, [])
        check('rewrite', None, ['Passed', 'Skipped'])
    for mode in ('rewrite', 'keep', 'skip'):
        check(mode, None, ['Failed', 'Passed'])
