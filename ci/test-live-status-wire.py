#!/usr/bin/env python3
"""Wire compatibility and checklist persistence using the real generated protobufs.

Run: python -m pip install grpcio-tools; python ci/test-live-status-wire.py
"""
import pathlib
import subprocess
import sys
import tempfile
from google.protobuf import descriptor_pb2, descriptor_pool, message_factory

root = pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    descriptor = pathlib.Path(tmp) / 'schema.pb'
    subprocess.run([sys.executable, '-m', 'grpc_tools.protoc',
                    '-I'+str(root/'source/proto'), '--include_imports',
                    '--descriptor_set_out='+str(descriptor),
                    *map(str, sorted((root/'source/proto').glob('*.proto')))], check=True)
    schema = descriptor_pb2.FileDescriptorSet.FromString(descriptor.read_bytes())
    pool = descriptor_pool.DescriptorPool()
    for file in schema.file:
        pool.Add(file)
    def message(name):
        return message_factory.GetMessageClass(pool.FindMessageTypeByName(name))
    Computer = message('proto.address_book.Computer')
    Book = message('proto.address_book.Data')
    HostStatus = message('proto.HostStatus')
    HostIdResponse = message('proto.HostIdResponse')
    PeerToRouter = message('proto.PeerToRouter')

    book = Book()
    row = book.root_group.computer.add(name='Checklist', address='101', operator_marked=True)
    recovered = Book.FromString(book.SerializeToString())
    assert recovered.root_group.computer[0].operator_marked
    recovered.root_group.computer[0].comment = 'Edited entry'
    assert Book.FromString(recovered.SerializeToString()).root_group.computer[0].operator_marked
    recovered.root_group.computer[0].operator_marked = False
    assert not Book.FromString(recovered.SerializeToString()).root_group.computer[0].operator_marked
    assert not Computer.FromString(b'').operator_marked

    # Old 2.7.2 messages omit the new capability/data. Never turn that into "unlocked".
    assert not HostIdResponse.FromString(b'').live_status_supported
    old_online = HostStatus.FromString(bytes([8, 2]))
    assert old_online.status == HostStatus.STATUS_ONLINE
    assert not old_online.details_available
    assert old_online.desktop_state == HostStatus.DESKTOP_UNKNOWN

    report = PeerToRouter()
    report.live_status.host_id = 101
    d = report.live_status.details
    d.local_ip.extend(['192.0.2.10', '198.51.100.10'])
    d.desktop_state = HostStatus.DESKTOP_LOCKED
    d.details_available = True
    assert PeerToRouter.FromString(report.SerializeToString()) == report

    # Actual previous schemas, obtained by removing ONLY the added fields/messages
    # from the descriptor. Old readers preserve the future fields on a round trip.
    old_schema = descriptor_pb2.FileDescriptorSet()
    old_schema.CopyFrom(schema)
    for file in old_schema.file:
        for msg in file.message_type:
            limits = {'Computer':17, 'HostIdResponse':5, 'HostStatus':1, 'PeerToRouter':6}
            if msg.name in limits:
                for i in reversed(range(len(msg.field))):
                    if msg.field[i].number > limits[msg.name]: del msg.field[i]
    old_pool = descriptor_pool.DescriptorPool()
    for file in old_schema.file: old_pool.Add(file)
    OldComputer = message_factory.GetMessageClass(old_pool.FindMessageTypeByName('proto.address_book.Computer'))
    assert Computer.FromString(OldComputer.FromString(row.SerializeToString()).SerializeToString()).operator_marked
    status = HostStatus(status=2, computer_name='WORKSTATION', details_available=True,
                        desktop_state=HostStatus.DESKTOP_LOCKED, local_ip=['192.0.2.10'])
    OldStatus = message_factory.GetMessageClass(old_pool.FindMessageTypeByName('proto.HostStatus'))
    old = OldStatus.FromString(status.SerializeToString())
    assert old.status == 2
    assert HostStatus.FromString(old.SerializeToString()) == status
print('PASS: complete protobuf schema, old/new status compatibility, unknown defaults, per-ID reports, checklist save/edit/uncheck')
