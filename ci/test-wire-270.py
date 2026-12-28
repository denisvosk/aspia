#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Baseline: denisvosk/aspia upstream-2.7 @ 488a77e13dc0c0ee07e4a6838e6ae400ae0c1c7f.
Offline compatibility gate for Aspia+. Never contact a Router or open sockets."""
from pathlib import Path
from tempfile import TemporaryDirectory
import argparse
from google.protobuf import descriptor_pb2, descriptor_pool, message_factory
from grpc_tools import protoc

root = Path(__file__).resolve().parents[1]
reference = root / "ci/compat-270"

def read(directory, output):
    directory = directory.resolve()
    names = sorted(f.name for f in directory.glob("*.proto"))
    if not names or protoc.main(["protoc", "-I"+str(directory),
            "--descriptor_set_out="+str(output), *names]):
        raise RuntimeError("Cannot compile schemas in " + str(directory))
    files = descriptor_pb2.FileDescriptorSet.FromString(output.read_bytes())
    pool = descriptor_pool.DescriptorPool()
    definitions = {}
    def collect(tree, prefix):
        for e in tree.enum_type:
            definitions[prefix+e.name] = ("enum", {v.name:v.number for v in e.value})
        for m in (tree.message_type if hasattr(tree, 'message_type') else tree.nested_type):
            name = prefix + m.name
            fields = {}
            for f in m.field:
                oneof = m.oneof_decl[f.oneof_index].name if f.HasField("oneof_index") else None
                fields[f.name] = (f.number,f.type,f.type_name,f.label,oneof,f.proto3_optional,f.default_value)
            definitions[name] = ("message", fields)
            collect(m, name+".")
    for f in files.file:
        if f.syntax != "proto3":
            raise ValueError("Only proto3 is supported: "+f.name)
        pool.Add(f)
        collect(f,f.package+".")
    def cls(name):
        return message_factory.GetMessageClass(pool.FindMessageTypeByName("proto."+name))
    return definitions, cls, len(names)

def differences(old, new):
    errors=[]
    for name, (kind, entries) in old.items():
        if name not in new or new[name][0]!=kind:
            errors.append(name + " removed or changed kind")
            continue
        fields = new[name][1]
        for field, signature in entries.items():
            if fields.get(field)!=signature:
                errors.append(f"{name}.{field}: {signature} -> {fields.get(field)}")
        if kind=="message":
            for field in fields.keys()-entries.keys():
                if fields[field][3] == descriptor_pb2.FieldDescriptorProto.LABEL_REQUIRED:
                    errors.append(name+"."+field+" new required field")
    return errors

def check(condition,label):
    if not condition:
        raise RuntimeError(label)

def exchange(old, new):
    count=0
    def via(msg, dest):
        nonlocal count
        wire=msg.SerializeToString()
        newmsg=dest(msg.DESCRIPTOR.name).FromString(wire)
        count+=1
        return newmsg
    hid=0xf018223344556677
    for src,dst in ((old,new),(new,old)):
        for kind in ("ClientHello","ServerHello","SessionChallenge","SessionResponse"):
            a=src(kind)()
            a.version.major=2;a.version.minor=7
            v=via(a,dst).version
            check((v.major,v.minor,v.patch)==(2,7,0),kind)
        a=src("PeerToRouter")();a.connection_request.host_id=hid
        check(via(a,dst).connection_request.host_id==hid,"connection request")
        a=src("PeerToRouter")();a.host_id_request.type=2;a.host_id_request.key=b'example'
        check(via(a,dst).host_id_request.key==b'example',"re-register")
        a=src("RouterToPeer")();a.connection_offer.host_data.host_id=hid
        check(via(a,dst).connection_offer.host_data.host_id==hid,"offer")
        a=src("PeerToRelay")(key_id=19,public_key=b'pub',data=b'test-only')
        b=via(a,dst)
        check((b.key_id,b.public_key,b.data)==(19,b'pub',b'test-only'),"relay envelope")
        a=src("RouterToRelay")();a.key_used.key_id=73
        check(via(a,dst).key_used.key_id==73,"key_used")
        a=src("RelayToRouter")();a.key_pool.peer_port=8070
        check(via(a,dst).key_pool.peer_port==8070,"key_pool")
        a=src("RouterToAdmin")();a.session_list.session.add(session_id=300,computer_name="ПК")
        check(via(a,dst).session_list.session[0].computer_name=="ПК","admin session list")
        a=src("AdminToRouter")();a.session_list_request.SetInParent()
        check(via(a,dst).HasField("session_list_request"),"admin request")
        a=src("HostToClient")();a.capabilities.video_encodings=1
        check(via(a,dst).capabilities.video_encodings==1,"Zstd capability")
        a=src("ClientToHost")();a.config.video_encoding=1;a.config.update_interval=30;a.config.scale_factor=100
        b=via(a,dst)
        check((b.config.video_encoding,b.config.update_interval,b.config.scale_factor)==(1,30,100),"desktop config")
        a=src("ClientToHost")();a.mouse_event.x=23;a.mouse_event.mask=1
        check(via(a,dst).mouse_event.x==23,"pointer")
        a=src("ClientToHost")();a.key_event.usb_keycode=0x70028;a.key_event.flags=4
        check(via(a,dst).key_event.usb_keycode==0x70028,"keyboard")
    reply=new("RouterToPeer")();details=reply.host_id_response
    details.host_id=hid;details.key=b"id"
    capabilities=("session_audit_supported","inventory_supported","live_status_supported",
                  "administrative_authorization_supported")
    for name in capabilities:
        if hasattr(details,name):setattr(details,name,True)
    legacy=via(reply,old).host_id_response
    check((legacy.host_id,legacy.key,legacy.error_code)==(hid,b"id",0),"legacy Router ID")
    # Simulate an actual legacy sender. Do not let retained unknown fields pollute this case.
    original=old("RouterToPeer")();original.host_id_response.host_id=hid
    flags=via(original,new).host_id_response
    check(not any(getattr(flags,name,False) for name in capabilities),"legacy defaults")
    a=old("ClientToHost")();a.config.video_encoding=1
    check(not getattr(via(a,new).config,"enable_rich_clipboard",False),"legacy plaintext fallback")
    print(f"PASS {count} cross-schema message parses; payloads only, no authentication or live network")

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("candidate",type=Path,nargs="?",default=root/"source/proto")
    args=ap.parse_args()
    with TemporaryDirectory() as d:
        old,o,no=read(reference,Path(d)/"baseline")
        new,n,nn=read(args.candidate,Path(d)/"candidate")
        check(no == 16 and len(old) == 251 and sum(len(x[1]) for x in old.values()) == 979,
              "incomplete 2.7.0 reference; restore the frozen schema files")
        errors=differences(old,new)
        if errors:
            raise SystemExit("BREAKING CHANGE:\n"+"\n".join(errors))
        print(f"PASS {no} -> {nn} files; {len(old)} legacy types; {sum(len(x[1]) for x in old.values())} field/enum assignments preserved")
        exchange(o,n)
if __name__=="__main__":main()
