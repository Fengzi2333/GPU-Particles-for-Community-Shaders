"""Dependency-aware FXC gate. The BAT remains the only stage/variant list.

FXC /P runs on every lookup: its real preprocessor resolves conditional/macro
includes and new higher-priority files, without a second include implementation.
Preprocessed source travels through a Windows named pipe, never a log or file.
A one-shot directory change notification makes concurrent input edits fail closed.
"""
from __future__ import annotations

import argparse
import base64
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import ctypes
from ctypes import wintypes
from datetime import datetime, timezone
import hashlib
import json
import locale
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import threading
import time
import uuid

ROOT = Path(__file__).resolve().parents[2]
CS = ROOT / 'CommunityShaders'
BAT = ROOT / 'tools/cs-check-shaders.bat'
STATE = CS / 'build/ALL/shader-check'
FALLBACK = r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
SCHEMA = 1
REDIRECT = ' >> "%LOG%" 2>&1'
STAGE_SENTINEL = 'rem SHADER_CHECK_STAGE_LIST_BEGIN'
DEFINE_VARIABLE = r'[A-Z][A-Z_]*_DEFINES'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def encoded(value):
    return json.dumps(value, sort_keys=True, separators=(',', ':'), ensure_ascii=True).encode('utf-8')


def dump(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, ensure_ascii=True) + '\n', encoding='utf-8', newline='\n')


def stable_bytes(path):
    before = path.stat()
    data = path.read_bytes()
    after = path.stat()
    require((before.st_size, before.st_mtime_ns, before.st_ctime_ns) ==
            (after.st_size, after.st_mtime_ns, after.st_ctime_ns) and len(data) == after.st_size,
            f'Input changed during read: {path}')
    return data


def record(path):
    path = path.resolve(strict=True)
    data = stable_bytes(path)
    return {'path': str(path), 'size': len(data), 'sha256': sha(data)}


def workspace_path(path):
    original, path = path.absolute(), path.resolve()
    require(path.is_relative_to(ROOT) and not path.is_relative_to(ROOT / 'extern'),
            'Input/output must remain in the workspace, outside extern')
    while original != ROOT and original.is_relative_to(ROOT):
        if original.exists():
            require(not original.is_symlink() and not (original.lstat().st_file_attributes & 0x400),
                    'Reparse points are unsupported in shader-check input/output paths')
        original = original.parent
    return path


def tokenize(text):
    tokens = []
    for match in re.finditer(r'"[^"\r\n]*"|[^\s"]+', text):
        require(not text[:match.start()].strip() if not tokens else
                text[tokens[-1]['end']:match.start()].isspace(), 'Mixed or malformed BAT token')
        raw = match[0]
        tokens.append({'raw': raw, 'value': raw[1:-1] if raw.startswith('"') else raw,
                       'end': match.end()})
    require(not tokens or not text[tokens[-1]['end']:].strip(), 'Malformed BAT tail')
    return tokens


def command_info(argv, cwd):
    """Accept only known FXC options; preserve every ordered argument verbatim."""
    values = {'defines': [], 'includes': []}
    flags, index = [], 1
    while index < len(argv) - 1:
        token = argv[index]
        if token in ('/nologo', '/O0', '/O1', '/O2', '/O3', '/Od', '/Ges', '/Gis', '/WX', '/Zpr', '/Zpc', '/Zi'):
            flags.append(token)
            index += 1
        else:
            require(token in ('/T', '/E', '/D', '/I', '/Fo') and index + 1 < len(argv) - 1,
                    f'Unknown or incomplete FXC option: {token}')
            value = argv[index + 1]
            if token in ('/D', '/I'):
                if token == '/D':
                    require(re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*(?:=[A-Za-z0-9_]+)?', value),
                            'Unsupported define (never evaluate shell substitutions)')
                values['defines' if token == '/D' else 'includes'].append(value)
            else:
                require(token not in values, f'Duplicate FXC option: {token}')
                values[token] = value
                if token == '/Fo':
                    values['output_index'] = index + 1
            index += 2
    require(values.get('/T') and values.get('/E') and values.get('/Fo') and
            argv[-1].lower().endswith('.hlsl'), 'Incomplete FXC command')
    for path in [argv[-1], *values['includes'], values['/Fo']]:
        workspace_path(cwd / path)
    require(workspace_path(cwd / values['/Fo']).is_relative_to(CS / 'build'),
            'FXC output must remain under CommunityShaders/build')
    values.update(source=argv[-1], flags=flags)
    return values


class Expander:
    """Fail-closed subset of the BAT grammar used by this project's stage list.

    Based on the independently audited gate-parallel02 expander; no variant list
    is reproduced here. Unknown executable lines, flags, substitutions, duplicate
    markers/outputs, missing immediate EXIT markers and dead labels are errors.
    """
    def __init__(self, source, compiler):
        if STAGE_SENTINEL in source:
            source = source.split(STAGE_SENTINEL, 1)[1]
        self.lines = source.splitlines()
        self.env = {'FXC': str(compiler)}
        self.main, self.labels, self.used_labels, self.commands = [], {}, set(), []
        self.cwd = None
        current = self.main
        for number, raw in enumerate(self.lines, 1):
            text = raw.strip()
            if text.startswith(':'):
                require(re.fullmatch(r':CHECK_[A-Z_]+', text) and text[1:] not in self.labels,
                        f'Unknown or duplicate BAT label at line {number}')
                current = self.labels[text[1:]] = []
            else:
                current.append((number, text))

    def substitute(self, text, args):
        def replace(match):
            if match[1] or match[2]:
                index = int(match[1] or match[2]) - 1
                require(index < len(args), 'Missing BAT parameter')
                return args[index]['value' if match[1] else 'raw']
            require(match[3] in self.env, f'Unknown BAT variable: {match[3]}')
            return self.env[match[3]]
        result = re.sub(r'%(?:~([1-9])|([1-9])|([A-Za-z_][A-Za-z0-9_]*)%)', replace, text)
        require('%' not in result, 'Unresolved BAT substitution')
        return result

    def compile(self, number, text, marker_number, marker_text, args):
        require(self.cwd and text.endswith(REDIRECT), 'Unknown FXC redirection or missing cwd')
        marker = re.fullmatch(r'echo ([A-Za-z0-9_%]+_EXIT)=%ERRORLEVEL% >> "%LOG%"', marker_text)
        require(marker and marker_number == number + 1, f'Missing immediate EXIT marker at {number}')
        argv = [token['value'] for token in tokenize(self.substitute(text[:-len(REDIRECT)], args))]
        require(argv[0] == self.env['FXC'], 'Compiler substitution differs')
        info = command_info(argv, Path(self.cwd))
        name = self.substitute(marker[1], args)
        require(re.fullmatch(r'[A-Za-z0-9_]+_EXIT', name), 'Unsafe EXIT marker')
        self.commands.append(dict(ordinal=len(self.commands) + 1, marker=name,
                                  argv=argv, cwd=self.cwd, line=number, **info))

    def assignment(self, text, args):
        match = re.fullmatch(r'set "(' + DEFINE_VARIABLE + r')=(.*)"', text)
        require(match, 'Unknown BAT define assignment')
        self.env[match[1]] = self.substitute(match[2], args)

    def routine(self, name, args):
        require(name in self.labels, f'Unknown BAT routine: {name}')
        self.used_labels.add(name)
        body = self.labels[name]
        parameters = [int(n) for _, text in body for n in re.findall(r'%~?([1-9])', text)]
        require(parameters and len(args) == max(parameters), f'Routine arity differs: {name}')
        before, pos, ended = len(self.commands), 0, False
        while pos < len(body):
            number, text = body[pos]
            pos += 1
            if not text or re.match(r'(?i)^rem(?:\s|$)', text):
                continue
            require(not ended, 'Executable line after BAT routine exit')
            if text == 'exit /b 0':
                ended = True
            elif text.startswith('set "'):
                self.assignment(text, args)
            elif match := re.fullmatch(r'if "%([1-9])" == "1" (set "' + DEFINE_VARIABLE + r'=.*")', text):
                argument = args[int(match[1]) - 1]['raw']
                require(argument in ('0', '1'), 'Conditional routine argument must be a bit')
                if argument == '1':
                    self.assignment(match[2], args)
            elif text.startswith('"%FXC%" '):
                require(pos < len(body), 'Missing routine EXIT marker')
                self.compile(number, text, *body[pos], args)
                pos += 1
            else:
                raise RuntimeError(f'Unknown BAT routine syntax at line {number}')
        require(ended and len(self.commands) == before + 1, f'Routine must compile exactly once: {name}')

    def call(self, number, text, bindings=None):
        bindings = dict(bindings or {})
        if match := re.fullmatch(r'for %%([A-Za-z]) in \(([A-Za-z0-9_ ]+)\) do (.+)', text):
            name, values, rest = match.groups()
            values = values.split()
            require(name not in bindings and 0 < len(values) <= 16 and len(set(values)) == len(values),
                    'Unsupported BAT loop')
            for value in values:
                self.call(number, rest, dict(bindings, **{name: value}))
            return
        def replace(match):
            require(match[1] in bindings, 'Undefined BAT FOR variable')
            return bindings[match[1]]
        expanded = re.sub(r'%%([A-Za-z])', replace, text)
        require('%' not in expanded, 'Unresolved BAT CALL substitution')
        tokens = tokenize(expanded)
        require(len(tokens) >= 2 and tokens[0]['value'] == 'call' and
                re.fullmatch(r':CHECK_[A-Z_]+', tokens[1]['value']), 'Unknown BAT CALL')
        self.routine(tokens[1]['value'][1:], tokens[2:])

    def parse(self):
        pos, ended, setup = 0, False, Counter()
        headers = ('@echo off', 'setlocal', 'set "FXC=fxc"',
                   'echo === SHADER CHECK === > "%LOG%"', 'echo RUN=%DATE% %TIME% >> "%LOG%"',
                   'echo SRC=%CD% >> "%LOG%"', 'echo FXC=%FXC% >> "%LOG%"',
                   'echo === DONE === >> "%LOG%"')
        while pos < len(self.main):
            number, text = self.main[pos]
            pos += 1
            if not text or re.match(r'(?i)^rem(?:\s|$)', text):
                continue
            require(not ended, 'Executable BAT line after main exit')
            if text in headers:
                setup[text] += 1
            elif match := re.fullmatch(r'cd /d "([^"%]+)"', text):
                require(Path(match[1]).resolve() == CS, 'Original compiler cwd differs')
                self.cwd = match[1]
                setup['cwd'] += 1
            elif match := re.fullmatch(r'set "LOG=([^"%]+)"', text):
                require(Path(match[1]).resolve() == ROOT / '_shader-check.log', 'Original log differs')
                setup['log'] += 1
            elif match := re.fullmatch(r'where fxc >nul 2>nul \|\| set "FXC=([^"%]+)"', text):
                require(match[1] == FALLBACK, 'Unexpected BAT compiler fallback')
                setup['compiler'] += 1
            elif match := re.fullmatch(r'if not exist "([^"%]+)" mkdir "([^"%]+)"', text):
                require(match[1] == match[2] and (CS / match[1]).resolve().is_relative_to(CS / 'build'),
                        'Unexpected BAT output mkdir')
            elif text.startswith('"%FXC%" '):
                require(pos < len(self.main), 'Missing main EXIT marker')
                self.compile(number, text, *self.main[pos], ())
                pos += 1
            elif text.startswith(('for ', 'call ')):
                self.call(number, text)
            elif text == 'exit /b 0':
                ended = True
            else:
                raise RuntimeError(f'Unknown BAT main syntax at line {number}')
        require(ended and all(setup[key] == 1 for key in (*headers, 'cwd', 'log', 'compiler')),
                'Incomplete or duplicate BAT setup')
        require(self.used_labels == set(self.labels), 'Unused BAT label')
        require(self.commands, 'Empty stage list')
        require(len({job['marker'] for job in self.commands}) == len(self.commands), 'Duplicate EXIT marker')
        require(len({job['/Fo'].lower() for job in self.commands}) == len(self.commands), 'Duplicate output path')
        return self.commands


# These APIs are deliberately local: no compiler/preprocessed source is uploaded.
class Overlapped(ctypes.Structure):
    _fields_ = [('Internal', ctypes.c_size_t), ('InternalHigh', ctypes.c_size_t),
                ('Offset', wintypes.DWORD), ('OffsetHigh', wintypes.DWORD), ('hEvent', wintypes.HANDLE)]


KERNEL = ctypes.WinDLL('kernel32', use_last_error=True) if os.name == 'nt' else None
INVALID = ctypes.c_void_p(-1).value
if KERNEL:
    for name in ('CreateNamedPipeW', 'CreateFileW', 'FindFirstChangeNotificationW'):
        getattr(KERNEL, name).restype = wintypes.HANDLE
    KERNEL.CreateNamedPipeW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                      wintypes.DWORD, wintypes.DWORD, wintypes.DWORD,
                                      wintypes.DWORD, wintypes.LPVOID]
    KERNEL.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                 wintypes.LPVOID, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    KERNEL.FindFirstChangeNotificationW.argtypes = [wintypes.LPCWSTR, wintypes.BOOL, wintypes.DWORD]
    KERNEL.ReadFile.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                               ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
    KERNEL.ConnectNamedPipe.argtypes = [wintypes.HANDLE, wintypes.LPVOID]
    KERNEL.CloseHandle.argtypes = [wintypes.HANDLE]
    KERNEL.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    KERNEL.FindCloseChangeNotification.argtypes = [wintypes.HANDLE]
    KERNEL.GetModuleFileNameW.argtypes = [wintypes.HMODULE, wintypes.LPWSTR, wintypes.DWORD]
    KERNEL.CreateEventW.restype = wintypes.HANDLE
    KERNEL.CreateEventW.argtypes = [wintypes.LPVOID, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR]
    KERNEL.ResetEvent.argtypes = [wintypes.HANDLE]
    KERNEL.ReadDirectoryChangesW.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                                           wintypes.BOOL, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
                                           ctypes.POINTER(Overlapped), wintypes.LPVOID]
    KERNEL.GetOverlappedResult.argtypes = [wintypes.HANDLE, ctypes.POINTER(Overlapped),
                                         ctypes.POINTER(wintypes.DWORD), wintypes.BOOL]
    KERNEL.CancelIoEx.argtypes = [wintypes.HANDLE, ctypes.POINTER(Overlapped)]


class InputWatch:
    """Source-only one-shot watch: change-and-restore still invalidates the run."""
    def __init__(self, directories):
        self.handles, self.registrations, self.signals = [], [], {}
        self.lock = threading.Lock()
        try:
            for item in sorted(set(directories)):
                path, recursive = item[:2]
                flags = item[2] if len(item) == 3 else 0x1 | 0x2 | 0x8 | 0x10 | 0x100
                handle = KERNEL.FindFirstChangeNotificationW(str(path), recursive, flags)
                require(handle != INVALID, f'Cannot watch input directory: {path}')
                self.handles.append(handle)
                self.registrations.append({'kind': 'source', 'directory': str(path),
                                           'recursive': recursive, 'flags': flags})
        except BaseException:
            self.close()
            raise

    def unchanged(self):
        with self.lock:
            for index, handle in enumerate(self.handles):
                status = KERNEL.WaitForSingleObject(handle, 0)
                if status != 258:
                    self.signals[index] = dict(self.registrations[index],
                        reason='source_notification' if status == 0 else 'source_watch_error',
                        wait_status=status, file_name=None)
            return not self.signals

    def snapshot(self):
        self.unchanged()
        with self.lock:
            return {'watches': list(self.registrations), 'signals': list(self.signals.values()),
                    'filename_detail': 'FindFirstChangeNotificationW does not report source filenames'}

    def close(self):
        for handle in self.handles:
            KERNEL.FindCloseChangeNotification(handle)
        self.handles.clear()


class _ToolChannel:
    """One armed, non-recursive ReadDirectoryChangesW stream."""
    def __init__(self, directory, names, buffer_size):
        self.directory, self.names = directory, names
        self.handle, self.event, self.overlapped = INVALID, None, None
        self.buffer = ctypes.create_string_buffer(buffer_size)
        try:
            # Pin the watched directory object. This does not restrict changes
            # to its children; unrelated sibling files/directories remain free.
            self.handle = KERNEL.CreateFileW(str(directory), 0x1, 0x1 | 0x2, None, 3,
                                             0x02000000 | 0x40000000, None)
            require(self.handle != INVALID, f'Cannot watch tool directory: {directory} (Win32 {ctypes.get_last_error()})')
            self.event = KERNEL.CreateEventW(None, True, False, None)
            require(self.event, f'Cannot create tool notification event: {directory}')
            self.arm()
        except BaseException:
            self.close()
            raise

    def arm(self):
        require(KERNEL.ResetEvent(self.event), 'Cannot reset tool notification event')
        self.overlapped = Overlapped()
        self.overlapped.hEvent = self.event
        if not KERNEL.ReadDirectoryChangesW(self.handle, self.buffer, len(self.buffer), False,
                0x1 | 0x2 | 0x8 | 0x10 | 0x40 | 0x100, None, ctypes.byref(self.overlapped), None):
            error = ctypes.get_last_error()
            require(error == 997, f'Cannot arm tool notifications: {self.directory} (Win32 {error})')

    def drain(self, owner):
        for _ in range(32):
            status = KERNEL.WaitForSingleObject(self.event, 0)
            if status == 258:
                return
            require(status == 0, f'Tool notification wait failed: {status}')
            count = wintypes.DWORD()
            if not KERNEL.GetOverlappedResult(self.handle, ctypes.byref(self.overlapped), ctypes.byref(count), False):
                error = ctypes.get_last_error()
                if error == 996:
                    return
                if error == 1022:
                    owner.signal(self.directory, 'notification_overflow')
                    self.arm()
                    return
                raise RuntimeError(f'Tool notification read failed: Win32 {error}')
            data = self.buffer.raw[:count.value]
            # Re-arm immediately; parse the copied bytes, never the live buffer.
            self.arm()
            if not data:
                owner.signal(self.directory, 'notification_overflow')
                return
            position = 0
            while True:
                require(position + 12 <= len(data), 'Truncated tool notification header')
                following, action, size = struct.unpack_from('<III', data, position)
                require(size > 0 and size % 2 == 0 and position + 12 + size <= len(data),
                        'Malformed tool notification name')
                name = data[position + 12:position + 12 + size].decode('utf-16-le')
                require(action in (1, 2, 3, 4, 5) and not any(c in name for c in '\\/:\0'),
                        'Malformed non-recursive tool notification')
                match = self.names.get(name.casefold())
                if match is not None:
                    owner.signal(self.directory, 'matched_tool_name', file_name=name,
                                 action={1: 'added', 2: 'removed', 3: 'modified', 4: 'renamed_from', 5: 'renamed_to'}[action],
                                 roles=match['roles'], targets=match['targets'])
                else:
                    owner.ignored_events += 1
                if not following:
                    break
                require(following >= 12 + size and following % 4 == 0 and position + following < len(data),
                        'Malformed tool notification chain')
                position += following
        owner.signal(self.directory, 'notification_drain_budget_exceeded')

    def close(self):
        if self.handle != INVALID:
            if self.overlapped is not None:
                KERNEL.CancelIoEx(self.handle, ctypes.byref(self.overlapped))
                count = wintypes.DWORD()
                KERNEL.GetOverlappedResult(self.handle, ctypes.byref(self.overlapped), ctypes.byref(count), True)
            KERNEL.CloseHandle(self.handle)
            self.handle = INVALID
        if self.event:
            KERNEL.CloseHandle(self.event)
            self.event = None


class ToolWatch:
    """Match actual candidate names; retain restore events, ignore unrelated names.

    A run-local collector drains buffers while FXC is busy. It never survives
    close(). Overflow, malformed streams and API errors are fail-closed.
    """
    def __init__(self, targets, buffer_size=65536):
        self.channels, self.classes, self.signals = [], {}, []
        self.ignored_events, self.dropped_signals = 0, 0
        self.lock, self.stop = threading.Lock(), threading.Event()
        self.thread, self.closed = None, False
        require(64 <= buffer_size <= 65536 and buffer_size % 4 == 0, 'Invalid tool notification buffer size')
        plans = {}
        try:
            for item in targets:
                target = Path(item['path'])
                parent = target.parent
                while True:
                    if parent not in self.classes:
                        self.classes[parent] = parent.is_dir()
                    if self.classes[parent]:
                        break
                    parent = parent.parent
                name = target.relative_to(parent).parts[0].casefold()
                entry = plans.setdefault(parent, {}).setdefault(name, {'roles': [], 'targets': []})
                role = 'tool_candidate' if parent == target.parent else 'tool_ancestor'
                if role not in entry['roles']:
                    entry['roles'].append(role)
                if str(target) not in entry['targets']:
                    entry['targets'].append(str(target))
            for directory, names in sorted(plans.items()):
                self.channels.append(_ToolChannel(directory, names, buffer_size))
            self.thread = threading.Thread(target=self.collect, name='shader-check-tool-watch', daemon=True)
            self.thread.start()
        except BaseException:
            self.close()
            raise

    def signal(self, directory, reason, **details):
        # Caller holds lock, except during single-threaded construction.
        if len(self.signals) < 128:
            self.signals.append({'kind': 'tool', 'directory': str(directory), 'reason': reason, **details})
        else:
            self.dropped_signals += 1

    def drain(self):
        for channel in self.channels:
            try:
                channel.drain(self)
            except Exception as error:
                self.signal(channel.directory, 'notification_error', error=str(error))

    def collect(self):
        while not self.stop.wait(0.005):
            with self.lock:
                self.drain()

    def unchanged(self):
        with self.lock:
            if not self.closed:
                self.drain()
            return not self.signals

    def validate_setup(self):
        with self.lock:
            for path, was_directory in self.classes.items():
                actual = path.is_dir()
                if actual != was_directory:
                    self.signal(path.parent, 'setup_classification_changed', file_name=path.name,
                                expected_directory=was_directory, actual_directory=actual, path=str(path),
                                roles=['tool_ancestor'])
            self.drain()
            stable = not self.signals
        require(stable, 'Input directory classification changed during tool watch setup; refusing run')

    def snapshot(self):
        self.unchanged()
        with self.lock:
            return {'watches': [{'kind': 'tool', 'directory': str(channel.directory), 'recursive': False,
                                'names': channel.names} for channel in self.channels],
                    'signals': list(self.signals), 'ignored_events': self.ignored_events,
                    'dropped_signals': self.dropped_signals}

    def close(self):
        if self.closed:
            return
        self.stop.set()
        if self.thread:
            self.thread.join(timeout=10)
            require(not self.thread.is_alive(), 'Tool notification collector did not terminate')
        for channel in self.channels:
            channel.close()
        self.closed = True


class CombinedWatch:
    """Keep source/tool provenance instead of flattening anonymous handles."""
    def __init__(self, source):
        self.source, self.tools = source, None

    def unchanged(self):
        source_stable = self.source.unchanged()
        tools_stable = self.tools.unchanged() if self.tools else True
        return source_stable and tools_stable

    def snapshot(self):
        return {'source': self.source.snapshot(), 'tools': self.tools.snapshot() if self.tools else None}

    def close(self):
        try:
            if self.tools:
                self.tools.close()
        finally:
            self.source.close()


class ToolLocks:
    """Hold existing compiler/tool files read-shared, denying writes/replacement."""
    def __init__(self, paths):
        self.handles = []
        try:
            for path in sorted(set(paths)):
                handle = KERNEL.CreateFileW(str(path), 0x80000000, 0x1, None, 3, 0x80, None)
                require(handle != INVALID, f'Cannot pin tool input: {path}')
                self.handles.append(handle)
        except BaseException:
            self.close()
            raise

    def close(self):
        for handle in self.handles:
            KERNEL.CloseHandle(handle)
        self.handles.clear()


class RunLock:
    def __init__(self, path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self.handle = KERNEL.CreateFileW(str(path), 0x80000000 | 0x40000000, 0, None, 4, 0x80, None)
        require(self.handle != INVALID, 'Another shader-check run owns the output/cache lock (or lock access denied)')

    def close(self):
        KERNEL.CloseHandle(self.handle)


class PreprocessPipe:
    """FXC /P writes into this bounded, in-memory byte pipe, not a source log."""
    def __init__(self):
        self.name = r'\\.\pipe\shader-check-' + uuid.uuid4().hex
        self.handle = KERNEL.CreateNamedPipeW(self.name, 0x1 | 0x80000, 0x1, 1, 65536, 65536, 0, None)
        require(self.handle != INVALID, 'Cannot create FXC preprocessing pipe')
        self.done = threading.Event()
        self.data = bytearray()
        self.error = None
        self.thread = threading.Thread(target=self.read, daemon=True)
        self.thread.start()

    def read(self):
        connected, idle_after_done = False, 0
        buffer, count = ctypes.create_string_buffer(65536), wintypes.DWORD()
        try:
            while True:
                if not connected:
                    if KERNEL.ConnectNamedPipe(self.handle, None):
                        connected = True
                    else:
                        error = ctypes.get_last_error()
                        # A tiny FXC may close before the first polling iteration.
                        # ERROR_NO_DATA still requires draining its buffered bytes.
                        require(error in (535, 536, 232), f'Preprocessing pipe connect failed: {error}')
                        connected = error in (535, 232)
                if connected:
                    if KERNEL.ReadFile(self.handle, buffer, len(buffer), ctypes.byref(count), None):
                        if count.value:
                            self.data.extend(buffer.raw[:count.value])
                            require(len(self.data) <= 256 * 1024 * 1024, 'Preprocessor output exceeded 256 MiB')
                            continue
                    else:
                        error = ctypes.get_last_error()
                        if error == 109:
                            return
                        require(error == 232, f'Preprocessing pipe read failed: {error}')
                if self.done.is_set():
                    idle_after_done += 1
                    if idle_after_done >= 20:
                        return
                time.sleep(0.002)
        except BaseException as error:
            self.error = error

    def finish(self):
        self.done.set()
        self.thread.join(timeout=10)
        require(not self.thread.is_alive(), 'Preprocessing pipe did not terminate')
        KERNEL.CloseHandle(self.handle)
        if self.error:
            raise self.error
        return bytes(self.data)


def decode(data):
    return data.decode(locale.getpreferredencoding(False), errors='replace')


def native(argv, cwd, timeout=900):
    start = time.perf_counter()
    try:
        result = subprocess.run(argv, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                timeout=timeout, check=False)
        return {'exit': result.returncode, 'stdout': decode(result.stdout), 'stderr': decode(result.stderr),
                'stdout_b64': base64.b64encode(result.stdout).decode('ascii'),
                'stderr_b64': base64.b64encode(result.stderr).decode('ascii'),
                'seconds': time.perf_counter() - start}
    except subprocess.TimeoutExpired as error:
        return {'exit': 124, 'stdout': decode(error.stdout or b''), 'stderr': decode(error.stderr or b'') +
                '\nshader-check: FXC timeout\n',
                'stdout_b64': base64.b64encode(error.stdout or b'').decode('ascii'),
                'stderr_b64': base64.b64encode(error.stderr or b'').decode('ascii'),
                'seconds': time.perf_counter() - start}


def preprocess_argv(job, pipe):
    argv = job['argv']
    # /P rejects compilation-only options, including /T and /E. FXC's /D and
    # /I preprocessor inputs retain their exact order; the complete original
    # target/entry/optimization/flags/output/source argv remains in the key.
    result, index = [argv[0]], 1
    while index < len(argv) - 1:
        token = argv[index]
        if token in ('/D', '/I'):
            result.extend(argv[index:index + 2])
            index += 2
        elif token in ('/Fo', '/T', '/E'):
            index += 2
        else:
            if token == '/nologo':
                result.append(token)
            index += 1
    return result + ['/P', pipe, argv[-1]]


def preprocess(job):
    pipe = PreprocessPipe()
    try:
        result = native(preprocess_argv(job, pipe.name), job['cwd'])
    finally:
        data = pipe.finish()
    result['data'] = data
    return result


def dependency_certificate(job, data):
    # FXC emits real #line transitions even for empty/guarded active includes.
    # No lexical include scanner or directory-wide content digest is used.
    paths = {workspace_path(Path(job['cwd']) / job['source'])}
    for name in re.findall(rb'^\s*#(?:line)?\s+\d+\s+"([^"\r\n]+)"', data, re.MULTILINE):
        text = decode(name).replace('\\\\', '\\')
        require(not text.startswith('<'), 'Unrecognized virtual FXC dependency')
        paths.add(workspace_path(Path(job['cwd']) / text))
    require(data and paths, 'FXC emitted no preprocessing certificate')
    roots = [workspace_path(Path(job['cwd']) / path) for path in job['includes']]
    roots.append(workspace_path(Path(job['cwd']) / job['source']).parent)
    require(all(any(path.is_relative_to(root) for root in roots) for path in paths),
            'FXC included a file outside the watched input roots')
    return {'preprocessed_sha256': sha(data), 'files': [record(path) for path in sorted(paths)]}


def is_dxbc(data):
    if len(data) < 36 or data[:4] != b'DXBC':
        return False
    size, count = struct.unpack_from('<II', data, 24)
    if size != len(data) or not 0 < count <= 1024 or 32 + 4 * count > size:
        return False
    offsets = struct.unpack_from('<' + 'I' * count, data, 32)
    return len(set(offsets)) == count and all(32 + 4 * count <= offset <= size - 8 and
        offset + 8 + struct.unpack_from('<I', data, offset + 4)[0] <= size for offset in offsets)


def compiler_imports(compiler):
    """Read the PE import table, not a guessed DLL version or version string."""
    data = stable_bytes(compiler)
    require(data[:2] == b'MZ' and len(data) >= 64, 'FXC is not a PE executable')
    pe = struct.unpack_from('<I', data, 60)[0]
    require(data[pe:pe + 4] == b'PE\0\0', 'Invalid FXC PE header')
    machine, sections = struct.unpack_from('<HH', data, pe + 4)
    optional_size = struct.unpack_from('<H', data, pe + 20)[0]
    optional = pe + 24
    magic = struct.unpack_from('<H', data, optional)[0]
    require(magic in (0x10b, 0x20b) and 0 < sections < 128, 'Unsupported FXC PE layout')
    directory = optional + (112 if magic == 0x20b else 96)
    imports_rva, imports_size = struct.unpack_from('<II', data, directory + 8)
    require(imports_rva and 20 <= imports_size <= 1024 * 1024, 'Missing FXC PE imports')
    table = optional + optional_size
    def offset(rva):
        for number in range(sections):
            section = table + 40 * number
            virtual_size, address, raw_size, raw = struct.unpack_from('<IIII', data, section + 8)
            if address <= rva < address + max(virtual_size, raw_size):
                result = raw + rva - address
                require(result < len(data), 'Invalid FXC PE RVA')
                return result
        raise RuntimeError('Unmapped FXC PE RVA')
    position, names = offset(imports_rva), []
    for _ in range(min(imports_size // 20, 1024)):
        descriptor = struct.unpack_from('<IIIII', data, position)
        if not any(descriptor):
            break
        start = offset(descriptor[3])
        end = data.find(b'\0', start, start + 256)
        require(end != -1, 'Invalid FXC import name')
        names.append(data[start:end].decode('ascii').lower())
        position += 20
    compilers = sorted(name for name in names if re.fullmatch(r'd3dcompiler_[0-9]+\.dll', name))
    require(compilers, 'Unsupported FXC: no normal-import D3DCompiler DLL to fingerprint')
    return {'machine': machine, 'compiler_dlls': compilers}


def tool_identity(compiler, cwds=(CS,)):
    """Hash executable, compiler DLL candidates, Python runtime and this runner.

    Read FXC's D3DCompiler DLL imports. Hash every normal-loader candidate,
    including absent candidates, so a new app-local/CWD/PATH override invalidates
    the identity. No environment values or source contents are written to logs.
    """
    compiler = Path(compiler).resolve(strict=True)
    imports = compiler_imports(compiler)
    windows = Path(os.environ.get('SystemRoot', r'C:\Windows'))
    directories = [compiler.parent, *cwds, windows / 'System32', windows / 'SysWOW64', windows,
                   *[Path(p) for p in os.get_exec_path() if p]]
    candidates = sorted({(directory / name).resolve() for directory in directories for name in imports['compiler_dlls']})
    files = [compiler, Path(sys.executable).resolve(), Path(__file__).resolve(), BAT]
    python_dll = ctypes.create_unicode_buffer(32768)
    require(KERNEL.GetModuleFileNameW(ctypes.pythonapi._handle, python_dll, len(python_dll)),
            'Cannot identify the loaded Python runtime DLL')
    files.append(Path(python_dll.value))
    return {'schema': SCHEMA, 'compiler_imports': imports, 'files': [record(path) for path in files],
            'd3dcompiler_candidates': [record(path) if path.is_file() else {'path': str(path), 'missing': True}
                                       for path in candidates], 'python_version': sys.version}


class Runner:
    def __init__(self, jobs, compiler, state=STATE, log=ROOT / '_shader-check.log', workers=4, full=False,
                 matrix_size=None, stage_list=None):
        require(KERNEL, 'This gate requires Windows FXC and Windows input-change notifications')
        self.jobs, self.compiler = jobs, str(Path(compiler).resolve(strict=True))
        self.state, self.log = workspace_path(state), workspace_path(log)
        require(self.state.is_relative_to(CS / 'build') and
                (self.log == ROOT / '_shader-check.log' or self.log.is_relative_to(CS / 'build')),
                'State/evidence must remain under CommunityShaders/build (except _shader-check.log)')
        self.workers, self.full = workers, full
        self.matrix_size = matrix_size if matrix_size is not None else len(jobs)
        # Copy the record computed from the exact bytes passed to Expander. A
        # fresh tool snapshot cannot establish provenance for an older plan.
        self.stage_list = dict(stage_list) if stage_list is not None else None
        self.count_lock = threading.Lock()
        self.compile_calls, self.preprocess_calls = 0, 0
        self.run_dir = self.state / 'runs' / (datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S') + '-' + uuid.uuid4().hex[:8])

    def process(self, job):
        started = time.perf_counter()
        result = {'ordinal': job['ordinal'], 'marker': job['marker'], 'status': 'FAILED', 'exit': 2,
                  'compiler_exit': None, 'preprocess_exit': None, 'stdout': '', 'stderr': '',
                  'stdout_b64': '', 'stderr_b64': ''}
        output = workspace_path(Path(job['cwd']) / job['/Fo'])
        try:
            require(self.watch.unchanged(), 'Input directory changed during run; no PASS/cache publication')
            with self.count_lock:
                self.preprocess_calls += 1
            pp = preprocess(job)
            result.update(preprocess_exit=pp['exit'])
            if pp['exit']:
                result.update(exit=pp['exit'], **{name: pp[name] for name in ('stdout', 'stderr', 'stdout_b64', 'stderr_b64')})
                return result
            certificate = dependency_certificate(job, pp['data'])
            identity = {'schema': SCHEMA, 'tools': self.tools, 'cwd': job['cwd'], 'argv': job['argv'],
                        'certificate': certificate}
            key = sha(encoded(identity))
            result.update(key=key, certificate=certificate)
            entry = self.state / 'cache' / (key + '.json')
            cached = None
            if not self.full:
                try:
                    cached = json.loads(entry.read_text(encoding='utf-8'))
                    binary = stable_bytes(output)
                    require(cached['identity'] == identity and cached['exit'] == 0 and is_dxbc(binary) and
                            sha(binary) == cached['binary_sha256'] and
                            sha(encoded(cached['diagnostics'])) == cached['diagnostics_sha256'], 'Invalid cached result')
                except (OSError, ValueError, KeyError, TypeError, RuntimeError):
                    cached = None
            if cached is not None:
                require(self.watch.unchanged(), 'Input directory changed during cache lookup')
                result.update(status='CACHE_HIT', exit=0, compiler_exit=None,
                              binary_sha256=cached['binary_sha256'], **cached['diagnostics'])
                return result
            output.parent.mkdir(parents=True, exist_ok=True)
            with self.count_lock:
                self.compile_calls += 1
            compiled = native(job['argv'], job['cwd'])
            result.update(status='COMPILED', exit=compiled['exit'], compiler_exit=compiled['exit'],
                          **{name: compiled[name] for name in ('stdout', 'stderr', 'stdout_b64', 'stderr_b64')})
            require(self.watch.unchanged(), 'Input directory changed while FXC ran; result rejected')
            if compiled['exit']:
                return result
            binary = stable_bytes(output)
            require(is_dxbc(binary), 'FXC returned success without a valid DXBC container')
            # The watcher spans preprocessing, hashing and compilation. Rehash the
            # closure as an additional guard, never accept mtime as content identity.
            require(all(record(Path(item['path'])) == item for item in certificate['files']),
                    'Input bytes changed while FXC ran')
            result['binary_sha256'] = sha(binary)
            diagnostics = {name: compiled[name] for name in ('stdout', 'stderr', 'stdout_b64', 'stderr_b64')}
            result['_pending'] = (entry, {'identity': identity, 'exit': 0, 'binary_sha256': sha(binary),
                                         'diagnostics': diagnostics, 'diagnostics_sha256': sha(encoded(diagnostics))})
            return result
        except Exception as error:
            result.update(exit=2, stderr=result['stderr'] + '\nshader-check: ' + str(error) + '\n')
            return result
        finally:
            result['seconds'] = time.perf_counter() - started

    def run(self):
        start = time.perf_counter()
        lock = RunLock(self.state / 'run.lock')
        self.watch, self.tool_locks = None, None
        try:
            self.run_dir.mkdir(parents=True)
            (self.state / 'cache').mkdir(parents=True, exist_ok=True)
            self.log.parent.mkdir(parents=True, exist_ok=True)
            roots = set()
            for job in self.jobs:
                require(job['argv'][0] == self.compiler, 'Job compiler identity differs')
                cwd = Path(job['cwd'])
                roots.update(workspace_path(cwd / path) for path in job['includes'])
                roots.add(workspace_path(cwd / job['source']).parent)
                workspace_path(cwd / job['/Fo']).parent.mkdir(parents=True, exist_ok=True)
            # Recurse only into actual input roots. Promoting a missing /I to
            # its recursive parent accidentally watches /Fo and our own evidence.
            directory_classes = {}
            def first_directory_class(path):
                if path not in directory_classes:
                    directory_classes[path] = path.is_dir()
                return directory_classes[path]
            directories = {root for root in roots if first_directory_class(root)}
            directories = {root for root in directories if not any(root != other and root.is_relative_to(other)
                                                                    for other in directories)}
            require(not any(self.state.is_relative_to(root) for root in directories),
                    'Cache/run outputs overlap an input watch root')
            watch_specs = {(path, True) for path in directories}
            for missing in roots - directories:
                if any(missing.is_relative_to(root) for root in directories):
                    continue
                # Never reclassify the missing root as its own ancestor: it
                # may have appeared after the first false result above. Bind
                # every probed ancestor too, including nested missing parents.
                parent = missing.parent
                while not first_directory_class(parent):
                    parent = parent.parent
                # All output directories were prepared above. Directory-name
                # notification detects creation of even the first missing path
                # component, without treating descendant binary writes as edits.
                watch_specs.add((parent, False, 0x2))
            self.watch = CombinedWatch(InputWatch(watch_specs))
            cwds = tuple(sorted({Path(job['cwd']) for job in self.jobs}))
            self.tools = tool_identity(self.compiler, cwds)
            tool_targets = self.tools['files'] + self.tools['d3dcompiler_candidates']
            # Pin all existing bytes before observing directory events. Missing
            # candidates are protected by exact names and first missing segments,
            # not by treating arbitrary activity anywhere on PATH as an edit.
            self.tool_locks = ToolLocks([Path(item['path']) for item in tool_targets if not item.get('missing')])
            self.watch.tools = ToolWatch(tool_targets)
            require(tool_identity(self.compiler, cwds) == self.tools, 'Tool identity changed during watch setup')
            if self.stage_list is not None:
                require(self.stage_list == record(BAT) and self.stage_list['path'] == str(BAT.resolve()),
                        'BAT stage list changed after expansion; refusing stale plan')
            self.watch.tools.validate_setup()
            # Validate the original classifications only after every watch is
            # installed. Comparing two fresh observations would miss a root (or
            # an intermediate ancestor) that appeared during watch selection.
            require(all(path.is_dir() == was_directory for path, was_directory in directory_classes.items()) and
                    self.watch.unchanged(), 'Input directory classification changed during watch setup; refusing run')
            with ThreadPoolExecutor(max_workers=self.workers) as pool:
                results = list(pool.map(self.process, self.jobs))
            stable = self.watch.unchanged() and tool_identity(self.compiler, cwds) == self.tools
            if not stable:
                for result in results:
                    result['exit'] = 2
                    result['stderr'] += '\nshader-check: Run inputs/tools changed; all PASS claims rejected\n'
            for job, result in zip(self.jobs, results, strict=True):
                if result['exit'] == 0:
                    try:
                        binary = stable_bytes(workspace_path(Path(job['cwd']) / job['/Fo']))
                        require(is_dxbc(binary) and sha(binary) == result['binary_sha256'],
                                'DXBC changed after worker completion')
                    except (OSError, RuntimeError) as error:
                        result['exit'] = 2
                        result['stderr'] += '\nshader-check: ' + str(error) + '\n'
            # Publish only after all workers finished and the run-wide stability
            # check succeeded. Partial/failed native compiles never become entries.
            for result in results:
                pending = result.pop('_pending', None)
                if pending and stable and result['exit'] == 0:
                    dump(*pending)
            if not self.watch.unchanged():
                stable = False
                for result in results:
                    result['exit'] = 2
                    result['stderr'] += '\nshader-check: Input changed during cache publication; run rejected\n'
            failures = sum(result['exit'] != 0 for result in results)
            summary = {'schema': SCHEMA, 'planned': len(self.jobs), 'matrix_size': self.matrix_size,
                       'plan_kind': 'stage_list' if self.stage_list is not None else 'explicit_jobs',
                       'stage_list': self.stage_list,
                       'partial': len(self.jobs) != self.matrix_size, 'full': self.full, 'jobs': self.workers,
                       'compiled': sum(r['status'] == 'COMPILED' for r in results),
                       'cache_hits': sum(r['status'] == 'CACHE_HIT' for r in results), 'failed': failures,
                       'fxc_compile_calls': self.compile_calls, 'fxc_preprocess_calls': self.preprocess_calls,
                       'inputs_stable': stable, 'seconds': time.perf_counter() - start,
                       'exit': 1 if failures else 0, 'run_dir': str(self.run_dir), 'results': results}
            summary['watch'] = self.watch.snapshot()
            dump(self.run_dir / 'commands.json', self.jobs)
            dump(self.run_dir / 'tools.json', self.tools)
            self.write_log(summary)
            summary['seconds'] = time.perf_counter() - start
            dump(self.run_dir / 'summary.json', summary)
            # This is the final successful validation point: every evidence/cache
            # write is complete before testing the one-shot watch. After it we
            # only print/return, or rewrite evidence that already reports failure.
            if not self.watch.unchanged():
                for result in results:
                    result['exit'] = 2
                    result['stderr'] += '\nshader-check: Inputs changed before evidence completed; run rejected\n'
                summary.update(inputs_stable=False, failed=len(results), exit=1, watch=self.watch.snapshot())
                self.write_log(summary)
                summary['seconds'] = time.perf_counter() - start
                dump(self.run_dir / 'summary.json', summary)
            print(f"SHADER_CHECK planned={len(self.jobs)} COMPILED={summary['compiled']} CACHE_HIT={summary['cache_hits']} "
                  f"FAILED={summary['failed']} FXC_COMPILE_CALLS={self.compile_calls} seconds={summary['seconds']:.3f}")
            print('SHADER_CHECK_EVIDENCE=' + str(self.run_dir))
            return summary
        except Exception:
            if self.watch:
                dump(self.run_dir / 'watch-failure.json', self.watch.snapshot())
            raise
        finally:
            if self.watch:
                self.watch.close()
            if self.tool_locks:
                self.tool_locks.close()
            lock.close()

    def write_log(self, summary):
        self.log.parent.mkdir(parents=True, exist_ok=True)
        with self.log.open('w', encoding='utf-8', newline='\n') as log:
            log.write('=== SHADER CHECK ===\nMODE=' + ('FULL' if self.full else 'INCREMENTAL') + '\n')
            log.write(f"MATRIX={summary['matrix_size']} SELECTED={summary['planned']} PARTIAL={int(summary['partial'])}\n")
            for result in summary['results']:
                name = result['marker'][:-5]
                log.write(f"\n[{result['status']}] {name}\n")
                log.write(f"NATIVE_RETURN_CODE={result['compiler_exit'] if result['compiler_exit'] is not None else 'NOT_RUN'}\n")
                log.write(f"PREPROCESS_RETURN_CODE={result['preprocess_exit']}\n")
                for stream in ('stdout', 'stderr'):
                    text = result[stream]
                    # Preserve both compiler streams byte-for-byte; decode only
                    # for the human aggregate log. No preprocessed source is here.
                    (self.run_dir / f"{result['ordinal']:04d}.{stream}.log").write_bytes(
                        base64.b64decode(result[stream + '_b64'], validate=True))
                    log.write(f"--- {stream} ({'cached diagnostics' if result['status'] == 'CACHE_HIT' else 'native'}) ---\n")
                    log.write(text)
                    if text and not text.endswith('\n'):
                        log.write('\n')
                log.write(f"{result['marker']}={result['exit']}\n")
            log.write(f"\nTOTAL={summary['planned']} COMPILED={summary['compiled']} CACHE_HIT={summary['cache_hits']} "
                      f"FAILED={summary['failed']} FXC_COMPILE_CALLS={self.compile_calls} "
                      f"FXC_PREPROCESS_CALLS={self.preprocess_calls}\n")
            log.write(f"INPUTS_STABLE={int(summary['inputs_stable'])}\n")
            log.write('WATCH_SIGNALS=' + json.dumps({name: value['signals'] if value else []
                      for name, value in summary['watch'].items()}, ensure_ascii=True) + '\n')
            log.write('=== DONE ===\n')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--full', action='store_true', help='force every selected DXBC compile; do not use result cache')
    parser.add_argument('--jobs', type=int, default=4, help='parallel FXC processes (default: 4)')
    parser.add_argument('--filter', default='', help='case-insensitive substring of the original EXIT marker (partial gate)')
    parser.add_argument('--list', action='store_true', help='audit/expand the BAT without invoking FXC')
    parser.add_argument('--fxc', help='FXC executable override (identity is content-hashed)')
    args = parser.parse_args(argv)
    require(1 <= args.jobs <= 32, '--jobs must be between 1 and 32')
    compiler = Path(args.fxc or shutil.which('fxc') or FALLBACK).resolve(strict=True)
    source_bytes = stable_bytes(BAT)
    source = source_bytes.decode('utf-8-sig')
    stage_list = {'path': str(BAT.resolve()), 'size': len(source_bytes), 'sha256': sha(source_bytes)}
    jobs = Expander(source, compiler).parse()
    total = len(jobs)
    if args.filter:
        jobs = [job for job in jobs if args.filter.casefold() in job['marker'].casefold()]
    require(jobs, 'Filter matched no shader checks')
    print(f"SHADER_CHECK_MATRIX={total} SELECTED={len(jobs)} PARTIAL={int(len(jobs) != total)}")
    if args.list:
        print('\n'.join(job['marker'] for job in jobs))
        return 0
    require(stable_bytes(BAT).decode('utf-8-sig') == source, 'BAT stage list changed during expansion')
    summary = Runner(jobs, compiler, workers=args.jobs, full=args.full, matrix_size=total,
                     stage_list=stage_list).run()
    return summary['exit']


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError) as error:
        print('SHADER_CHECK_FAILED: ' + str(error), file=sys.stderr)
        sys.exit(2)
