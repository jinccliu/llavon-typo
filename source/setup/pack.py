# pack.py <package directory> <payload.bin>: the files of the package in the
# format that setup.cpp reads, compressed by Windows (LZMS).
import ctypes, pathlib, struct, sys

source, target = map(pathlib.Path, sys.argv[1:3])
data = bytearray()
for path in sorted(p for p in source.rglob("*") if p.is_file() and p.suffix != ".cmd"):
    name = str(path.relative_to(source)).encode("utf-16-le")
    contents = path.read_bytes()
    data += struct.pack("<II", len(name) // 2, len(contents)) + name + contents
if not data:
    sys.exit(f"{source}: no files")

cabinet = ctypes.WinDLL("cabinet", use_last_error=True)
handle, size = ctypes.c_void_p(), ctypes.c_size_t()
block = ctypes.c_uint32(64 << 20)
LZMS, BLOCK_SIZE = 5, 1
out = ctypes.create_string_buffer(len(data) + 65536)
cabinet.CreateCompressor.argtypes = [ctypes.c_uint32, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
cabinet.SetCompressorInformation.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_size_t]
cabinet.CloseCompressor.argtypes = [ctypes.c_void_p]
cabinet.Compress.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
for step in (
    lambda: cabinet.CreateCompressor(LZMS, None, ctypes.byref(handle)),
    lambda: cabinet.SetCompressorInformation(handle, BLOCK_SIZE, ctypes.byref(block), 4),
    lambda: cabinet.Compress(handle, bytes(data), len(data), out, len(out), ctypes.byref(size)),
):
    if not step():
        raise ctypes.WinError(ctypes.get_last_error())
cabinet.CloseCompressor(handle)
target.write_bytes(out.raw[: size.value])
print(len(data), "->", size.value)
