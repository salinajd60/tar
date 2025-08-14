# This will embed a binary file into the binary. The file can be loaded with `SOMNIA_DEFINE_EMBEDDED_BINARY_FILE`.
def embed_binary(name, src, symbol_name):
    native.genrule(
        name = name,
        srcs = [src],
        outs = [name + ".o"],
        cmd = """
cp $(location {src}) ./{symbol_name} &&
objcopy --input binary --output elf64-x86-64 --binary-architecture i386 {symbol_name} $@
""".format(src = src, symbol_name = symbol_name),
    )
