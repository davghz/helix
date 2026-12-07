#!/usr/bin/env python3
# Generate structured adversarial Mach-O inputs for hxValidate.
import os, struct, shutil

MH_MAGIC_64=0xFEEDFACF; CPU_ARM64=0x0100000C; SUB_ALL=0; SUB_ARM64E=2
MH_DYLIB=6; MH_EXECUTE=2
LC_ID_DYLIB=0xD; LC_UUID=0x1B; LC_LOAD_DYLIB=0xC; LC_SEGMENT_64=0x19
FAT_MAGIC=0xCAFEBABE; FAT_MAGIC_64=0xCAFEBABF
PATH_MAX=1024

OUT="corpus"
shutil.rmtree(OUT, ignore_errors=True); os.makedirs(OUT)
expect={}
def emit(name, data, exp):
    with open(os.path.join(OUT,name),"wb") as f: f.write(data)
    expect[name]=exp

def align8(b): return b + b"\x00"*((8-len(b)%8)%8)

def id_dylib(name=b"/x/Helix\x00", cmd=LC_ID_DYLIB, name_off=24, cmdsize=None):
    body=struct.pack("<IIIIII", cmd, 0, name_off, 0, 0x10000, 0x10000)  # placeholder cmdsize
    payload=body+name
    payload=align8(payload)
    if cmdsize is None: cmdsize=len(payload)
    payload=struct.pack("<II",cmd,cmdsize)+payload[8:]
    return payload

def uuid_cmd(size=24):
    return struct.pack("<II",LC_UUID,size)+b"\xAA"*16

def header(ncmds, sizeofcmds, filetype=MH_DYLIB, cpu=CPU_ARM64, sub=SUB_ALL, magic=MH_MAGIC_64):
    return struct.pack("<IIIIIIII", magic, cpu, sub, filetype, ncmds, sizeofcmds, 0, 0)

def thin(cmds, ncmds=None, sizeofcmds=None, **hk):
    body=b"".join(cmds)
    if ncmds is None: ncmds=len(cmds)
    if sizeofcmds is None: sizeofcmds=len(body)
    return header(ncmds,sizeofcmds,**hk)+body

# --- valid baseline ---
emit("valid_thin.bin", thin([id_dylib()]), 1)
emit("valid_thin_uuid.bin", thin([id_dylib(), uuid_cmd()]), 1)

# --- truncation ---
emit("trunc_empty.bin", b"", 0)
emit("trunc_magic_only.bin", struct.pack("<I",MH_MAGIC_64), 0)
emit("trunc_header_partial.bin", header(1,0)[:20], 0)
emit("bad_magic.bin", header(1,0,magic=0xDEADBEEF), 0)

# --- header field abuse ---
emit("not_dylib.bin", thin([id_dylib()], filetype=MH_EXECUTE), 0)
emit("wrong_cpu.bin", thin([id_dylib()], cpu=0x7), 0)
emit("ncmds_zero.bin", header(0,0)+b"", 0)
base=thin([id_dylib()])
# sizeofcmds larger than file
emit("sizeofcmds_huge.bin", header(1,0x7fffff00)+base[32:], 0)
# ncmds absurd vs sizeofcmds
emit("ncmds_absurd.bin", header(100000, len(base)-32)+base[32:], 0)
# sizeofcmds overflows slice
emit("sizeofcmds_gt_size.bin", header(1, 0x100000)+base[32:], 0)

# --- load command bounds ---
def thin_one(lc, ncmds=1, sizeofcmds=None):
    return thin([lc], ncmds=ncmds, sizeofcmds=sizeofcmds)
emit("lc_cmdsize_zero.bin", thin([struct.pack("<II",LC_ID_DYLIB,0)+b"\x00"*16], sizeofcmds=24), 0)
emit("lc_cmdsize_tiny.bin", thin([struct.pack("<II",LC_ID_DYLIB,4)+b"\x00"*16], sizeofcmds=24), 0)
emit("lc_cmdsize_unaligned.bin", thin([struct.pack("<II",LC_ID_DYLIB,13)+b"\x00"*16], sizeofcmds=24), 0)
# cmdsize > left (sizeofcmds)
emit("lc_cmdsize_overrun.bin", thin([struct.pack("<II",LC_ID_DYLIB,64)+b"\x00"*16], ncmds=1, sizeofcmds=24), 0)

# --- dylib name offset abuse ---
emit("dylib_name_off_zero.bin", thin([id_dylib(name_off=0)]), 0)
emit("dylib_name_off_eq_cmdsize.bin", thin([id_dylib(name_off=40, name=b"abc\x00")]), 0)
# name with no NUL terminator inside cmdsize
nonul=struct.pack("<IIIIII",LC_ID_DYLIB,32,24,0,0,0)+b"A"*8  # 8 bytes, no NUL, cmdsize=32
emit("dylib_name_no_nul.bin", thin([nonul], sizeofcmds=32), 0)
# empty name (offset points to immediate NUL)
emit("dylib_name_empty.bin", thin([id_dylib(name=b"\x00")]), 0)
# name length >= PATH_MAX
longname=(b"B"*(PATH_MAX+8))+b"\x00"
emit("dylib_name_toolong.bin", thin([id_dylib(name=longname)]), 0)

# --- UUID / dup / missing ---
emit("uuid_bad_size.bin", thin([id_dylib(), struct.pack("<II",LC_UUID,16)+b"\xAA"*8]), 0)
emit("uuid_dup.bin", thin([id_dylib(), uuid_cmd(), uuid_cmd()]), 0)
emit("id_dylib_dup.bin", thin([id_dylib(), id_dylib()]), 0)
emit("missing_install_name.bin", thin([struct.pack("<II",LC_LOAD_DYLIB,32)+struct.pack("<IIII",24,0,0,0)+b"/l\x00\x00\x00\x00\x00\x00"]), 0)
# off != sizeofcmds (sizeofcmds bigger than commands consume)
idl=id_dylib()
emit("cmd_count_mismatch.bin", header(1, len(idl)+8)+idl+b"\x00"*8, 0)

# --- fat archive abuse (big-endian on disk) ---
def fat(arches, magic=FAT_MAGIC, wide=False):
    h=struct.pack(">II", magic, len(arches))
    body=b""
    for a in arches: body+=a
    return h,body
def farch(cpu,sub,off,size,align): return struct.pack(">IIIII",cpu,sub,off,size,align)
def farch64(cpu,sub,off,size,align,reserved=0): return struct.pack(">IIQQII",cpu,sub,off,size,align,reserved)

valid_slice=thin([id_dylib()])
# nfat_arch=0
emit("fat_nfat_zero.bin", struct.pack(">II",FAT_MAGIC,0), 0)
# huge count
emit("fat_nfat_huge.bin", struct.pack(">II",FAT_MAGIC,0x10000)+b"\x00"*32, 0)
# arch table end > total
emit("fat_table_overrun.bin", struct.pack(">II",FAT_MAGIC,5)+b"\x00"*8, 0)
# slice size zero
h=struct.pack(">II",FAT_MAGIC,1); a=farch(CPU_ARM64,SUB_ALL,4096,0,12)
emit("fat_slice_size_zero.bin", h+a+b"\x00"*(4096-len(h)-len(a))+valid_slice, 0)
# slice offset inside table
emit("fat_slice_off_in_table.bin", struct.pack(">II",FAT_MAGIC,1)+farch(CPU_ARM64,SUB_ALL,4,16,0)+b"\x00"*64, 0)
# slice offset beyond total
emit("fat_slice_off_beyond.bin", struct.pack(">II",FAT_MAGIC,1)+farch(CPU_ARM64,SUB_ALL,0x999999,16,0)+b"\x00"*64, 0)
# align >= 63
emit("fat_align_huge.bin", struct.pack(">II",FAT_MAGIC,1)+farch(CPU_ARM64,SUB_ALL,4096,16,63)+b"\x00"*8192, 0)
# unaligned start
emit("fat_unaligned.bin", struct.pack(">II",FAT_MAGIC,1)+farch(CPU_ARM64,SUB_ALL,4097,16,12)+b"\x00"*8192, 0)
# overlapping slices
h2=struct.pack(">II",FAT_MAGIC,2)+farch(CPU_ARM64,SUB_ALL,4096,4096,12)+farch(CPU_ARM64,SUB_ARM64E,5000,4096,3)
emit("fat_overlap.bin", h2+b"\x00"*16384, 0)
# duplicate arch
h3=struct.pack(">II",FAT_MAGIC,2)+farch(CPU_ARM64,SUB_ALL,4096,4096,12)+farch(CPU_ARM64,SUB_ALL,8192,4096,12)
emit("fat_dup_arch.bin", h3+b"\x00"*16384, 0)
# fat64 reserved nonzero
h4=struct.pack(">II",FAT_MAGIC_64,1)+farch64(CPU_ARM64,SUB_ALL,4096,16,12,reserved=1)
emit("fat64_reserved.bin", h4+b"\x00"*8192, 0)
# valid fat wrapping a valid slice (aligned to 4096)
pad=4096-(8+20)
h5=struct.pack(">II",FAT_MAGIC,1)+farch(CPU_ARM64,SUB_ALL,4096,len(valid_slice),12)
emit("fat_valid.bin", h5+b"\x00"*pad+valid_slice, 1)
# fat slice points past EOF for the inner header
emit("fat_slice_trunc_inner.bin", struct.pack(">II",FAT_MAGIC,1)+farch(CPU_ARM64,SUB_ALL,4096,4096,12)+b"\x00"*(4096+8), 0)

print(f"generated {len(expect)} cases")
import json
with open("expect.json","w") as f: json.dump(expect,f)
