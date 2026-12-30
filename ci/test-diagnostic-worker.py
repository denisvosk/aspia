#!/usr/bin/env python3
"""Read-only collector smoke on the isolated Windows runner; never a fleet command."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--service', type=Path, required=True)
    parser.add_argument('--protoc', type=Path, required=True)
    parser.add_argument('--schema', type=Path, required=True)
    parser.add_argument('--config', type=Path, required=True)
    args = parser.parse_args()
    if os.name != 'nt' or os.environ.get('GITHUB_ACTIONS') != 'true' or os.environ.get('RUNNER_OS') != 'Windows':
        raise RuntimeError('This smoke test requires an isolated GitHub Windows runner')
    spec = importlib.util.spec_from_file_location('inventory_probe', Path(__file__).with_name('test-inventory-worker.py'))
    probe = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(probe)
    service, protoc, schema, config = (p.resolve(strict=True) for p in (args.service, args.protoc, args.schema, args.config))
    original = config.read_bytes()
    settings = json.loads(original.decode('utf-8-sig'))
    # These read-only fixtures must never activate maintenance on the build runner.
    settings['AutomaticCleanupEnabled'] = 'false'

    def request(modules, channel, limit=5, before=0, policy=1):
        if policy is None:
            settings.pop('DiagnosticPolicyVersion', None)
        else:
            settings['DiagnosticPolicyVersion'] = str(policy)
        if modules is None:
            settings.pop('DiagnosticModules', None)
        else:
            settings['DiagnosticModules'] = str(modules)
        prepared = json.dumps(settings, ensure_ascii=False).encode('utf-8')
        config.write_bytes(prepared)
        code, payload, _ = probe.run_bounded([service, f'--diagnostics-stdout={channel},1,{before},{limit}'],
            timeout=35, stdout_limit=1024 * 1024, cwd=service.parent)
        if code or not payload:
            raise RuntimeError(f'Diagnostic helper failed: code={code}, bytes={len(payload)}')
        if config.read_bytes() != prepared:
            raise RuntimeError('Read-only diagnostic helper changed Host settings')
        code, text, _ = probe.run_bounded([protoc, '--decode=proto.system_info.DiagnosticsReport',
            f'--proto_path={schema.parent}', schema.name], data=payload, timeout=10,
            stdout_limit=2 * 1024 * 1024, cwd=schema.parent)
        if code:
            raise RuntimeError('Collector output is not a valid DiagnosticsReport')
        return text.decode('utf-8')

    try:
        fresh = request(None, 0, policy=None)
        if not re.search(r'^enabled_modules: 63\r?$', fresh, re.M):
            raise RuntimeError('Fresh diagnostic settings must enable all sources')
        migrated = request(0, 0, policy=0)
        if not re.search(r'^enabled_modules: 63\r?$', migrated, re.M):
            raise RuntimeError('Legacy Host opt-in settings must migrate once to Router-admin defaults')
        disabled = request(0, 0)
        if not re.search(r'^status: DISABLED\r?$', disabled, re.M) or re.search(r'^(events|checks) \{', disabled, re.M):
            raise RuntimeError('Disabled modules leaked diagnostic data')
        disk = request(4, 0)
        if not re.search(r'^status: SUCCESS\r?$', disk, re.M) or 'key: "system_disk"' not in disk:
            raise RuntimeError('System volume query failed')
        if not re.search(r'^host_version: "\d+\.\d+\.\d+\.\d+"\r?$', disk, re.M):
            raise RuntimeError('Diagnostic identity omitted the full Host version')
        denied_review = request(63, 5)
        if not re.search(r'^status: DISABLED\r?$', denied_review, re.M) or 'disk_review {' in denied_review:
            raise RuntimeError('Default disk space permission must not expose files')
        snapshot = request(63, 0)
        if 'disk_review {' in snapshot or 'key: "windows_update_restart"' not in snapshot or 'key: "antivirus_signatures"' not in snapshot:
            raise RuntimeError('Wrong snapshot scope or missing Windows checks')
        if not re.search(r'^status: SUCCESS\r?$', snapshot, re.M) or 'key: "antivirus"' not in snapshot or 'key: "shadow_copies"' not in snapshot:
            raise RuntimeError('Antivirus/VSS provider failed to return a state (unknown is allowed)')
        channel_denied = request(4, 1)
        if not re.search(r'^status: DISABLED\r?$', channel_denied, re.M):
            raise RuntimeError('A disabled event source was queried')
        system = request(16, 1)
        if not re.search(r'^status: SUCCESS\r?$', system, re.M):
            raise RuntimeError('Native System event query failed')
        if len(re.findall(r'^events \{', system, re.M)) > 5:
            raise RuntimeError('Collector exceeded the event page bound')
        records = re.findall(r'^  record_id: (\d+)\r?$', system, re.M)
        if records:
            # A second independent reader can obtain a record returned to the first.
            # This uses a fresh helper and no shared delivery/acknowledgement state.
            record = int(records[0])
            again = request(16, 1, limit=1, before=record + 1)
            if str(record) not in re.findall(r'^  record_id: (\d+)\r?$', again, re.M):
                raise RuntimeError('A retained event was unavailable to an independent second read')
        # Exercise the actual installed Windows SMB helper in its bounded child
        # process. It enumerates metadata and rejects four invalid close requests
        # before any NetFileClose call; no test share or file is created/closed.
        prepared = config.read_bytes()
        code, payload, _ = probe.run_bounded([service, '--network-resources-self-test'],
            timeout=60, stdout_limit=4096, cwd=service.parent)
        marker = b'network-resources-native: passed (bounded metadata and invalid-close rejection)'
        if code or marker not in payload.splitlines():
            raise RuntimeError(f'Installed network-resource self-test failed: code={code}')
        if config.read_bytes() != prepared:
            raise RuntimeError('Network-resource self-test changed Host settings')
        # No raw host names, paths or native event text in public CI output.
        print('Installed diagnostic helper: opt-out, source policy, system volume, full version and native event bounds passed.')
        print('Installed network-resource helper: bounded metadata and invalid-close rejection passed.')
    finally:
        config.write_bytes(original)


if __name__ == '__main__':
    main()
