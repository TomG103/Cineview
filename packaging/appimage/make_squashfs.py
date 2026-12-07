#!/usr/bin/env python3
"""Deterministic SquashFS 4.0 (zlib, little-endian) image builder for AppImage Type 2."""

import os
import stat
import struct
import sys
import zlib
from pathlib import Path

SQUASHFS_MAGIC = 0x73717368  # "hsqs" little-endian
ZLIB_COMPRESSION = 1
BLOCK_SIZE = 131072  # 128 KiB
BLOCK_LOG = 17
META_BLOCK_SIZE = 8192

SQUASHFS_DIR_TYPE = 1
SQUASHFS_REG_TYPE = 2
SQUASHFS_SYMLINK_TYPE = 3

# Superblock flags: NO_FRAGMENTS (0x0010) | NO_XATTR (0x0200)
SUPER_FLAGS = 0x0010 | 0x0200
INVALID_BLK = 0xFFFFFFFFFFFFFFFF
INVALID_FRAG = 0xFFFFFFFF
FIXED_MTIME = 1700000000


class MetaWriter:
    """Packs uncompressed metadata into 8 KiB zlib-compressed SquashFS metadata blocks."""

    def __init__(self) -> None:
        self.blocks = bytearray()
        self.cur = bytearray()
        self.cur_block_start = 0

    def current_ref(self) -> int:
        if len(self.cur) == META_BLOCK_SIZE:
            self._flush_one()
        return (self.cur_block_start << 16) | len(self.cur)

    def current_pos(self) -> tuple[int, int]:
        if len(self.cur) == META_BLOCK_SIZE:
            self._flush_one()
        return self.cur_block_start, len(self.cur)

    def write(self, data: bytes) -> None:
        mv = memoryview(data)
        pos = 0
        while pos < len(mv):
            if len(self.cur) == META_BLOCK_SIZE:
                self._flush_one()
            space = META_BLOCK_SIZE - len(self.cur)
            take = min(space, len(mv) - pos)
            self.cur.extend(mv[pos : pos + take])
            pos += take

    def _flush_one(self) -> None:
        if not self.cur:
            return
        raw = bytes(self.cur)
        comp = zlib.compress(raw, 6)
        if len(comp) < len(raw):
            self.blocks.extend(struct.pack("<H", len(comp)))
            self.blocks.extend(comp)
        else:
            self.blocks.extend(struct.pack("<H", len(raw) | 0x8000))
            self.blocks.extend(raw)
        self.cur.clear()
        self.cur_block_start = len(self.blocks)

    def finish(self) -> bytes:
        self._flush_one()
        return bytes(self.blocks)


class Node:
    def __init__(self, name: str, path: Path, st: os.stat_result) -> None:
        self.name = name
        self.path = path
        self.mode = stat.S_IMODE(st.st_mode)
        if stat.S_ISLNK(st.st_mode):
            self.kind = SQUASHFS_SYMLINK_TYPE
        elif stat.S_ISDIR(st.st_mode):
            self.kind = SQUASHFS_DIR_TYPE
        elif stat.S_ISREG(st.st_mode):
            self.kind = SQUASHFS_REG_TYPE
        else:
            raise ValueError(f"Unsupported special file in AppDir: {path}")
        self.children: list[Node] = []
        self.inode_num = 0
        self.parent_inode_num = 0
        self.inode_ref = 0
        self.data_start = 0
        self.file_size = 0
        self.block_sizes: list[int] = []
        self.symlink_target = b""


def scan_tree(root_path: Path) -> tuple[Node, list[Node]]:
    root_st = os.lstat(root_path)
    root = Node("", root_path, root_st)
    all_nodes: list[Node] = []

    def walk_dir(dir_node: Node) -> None:
        entries = sorted(os.listdir(dir_node.path), key=lambda s: s.encode("utf-8"))
        for name in entries:
            child_path = dir_node.path / name
            st = os.lstat(child_path)
            if not (stat.S_ISDIR(st.st_mode) or stat.S_ISREG(st.st_mode) or stat.S_ISLNK(st.st_mode)):
                continue
            child = Node(name, child_path, st)
            dir_node.children.append(child)
            if child.kind == SQUASHFS_DIR_TYPE:
                walk_dir(child)
            all_nodes.append(child)

    walk_dir(root)
    all_nodes.append(root)

    for idx, node in enumerate(all_nodes, start=1):
        node.inode_num = idx
    root.parent_inode_num = len(all_nodes) + 1
    for node in all_nodes:
        if node.kind == SQUASHFS_DIR_TYPE:
            for ch in node.children:
                ch.parent_inode_num = node.inode_num

    return root, all_nodes


def build_squashfs(source_dir: Path, out_file: Path) -> None:
    root, nodes = scan_tree(source_dir)

    data_region = bytearray()
    data_base_offset = 96  # Immediately after 96-byte superblock

    # 1. Compress regular file blocks (with simple hash deduplication)
    dedup_cache: dict[tuple[int, bytes], tuple[int, list[int]]] = {}
    import hashlib

    for node in nodes:
        if node.kind == SQUASHFS_SYMLINK_TYPE:
            target = os.readlink(node.path)
            node.symlink_target = target.encode("utf-8")
            node.file_size = len(node.symlink_target)
        elif node.kind == SQUASHFS_REG_TYPE:
            raw_bytes = node.path.read_bytes()
            node.file_size = len(raw_bytes)
            if node.file_size == 0:
                node.data_start = 0
                node.block_sizes = []
                continue

            digest = hashlib.sha256(raw_bytes).digest()
            key = (node.file_size, digest)
            if key in dedup_cache:
                node.data_start, node.block_sizes = dedup_cache[key]
                continue

            start_off = data_base_offset + len(data_region)
            bsizes: list[int] = []
            for off in range(0, node.file_size, BLOCK_SIZE):
                chunk = raw_bytes[off : off + BLOCK_SIZE]
                comp = zlib.compress(chunk, 6)
                if len(comp) < len(chunk):
                    data_region.extend(comp)
                    bsizes.append(len(comp))
                else:
                    data_region.extend(chunk)
                    bsizes.append(len(chunk) | (1 << 24))
            node.data_start = start_off
            node.block_sizes = bsizes
            dedup_cache[key] = (start_off, bsizes)

    # 2. Emit inodes & directory tables bottom-up (children have inode_ref before parent dir encodes entries)
    inode_writer = MetaWriter()
    dir_writer = MetaWriter()

    for node in nodes:
        if node.kind == SQUASHFS_REG_TYPE:
            node.inode_ref = inode_writer.current_ref()
            hdr = struct.pack(
                "<HHHHIIIIII",
                SQUASHFS_REG_TYPE,
                node.mode,
                0,
                0,
                FIXED_MTIME,
                node.inode_num,
                node.data_start,
                INVALID_FRAG,
                0,
                node.file_size,
            )
            inode_writer.write(hdr)
            if node.block_sizes:
                inode_writer.write(struct.pack(f"<{len(node.block_sizes)}I", *node.block_sizes))
        elif node.kind == SQUASHFS_SYMLINK_TYPE:
            node.inode_ref = inode_writer.current_ref()
            hdr = struct.pack(
                "<HHHHIIII",
                SQUASHFS_SYMLINK_TYPE,
                0o777,
                0,
                0,
                FIXED_MTIME,
                node.inode_num,
                1,
                len(node.symlink_target),
            )
            inode_writer.write(hdr)
            inode_writer.write(node.symlink_target)
        elif node.kind == SQUASHFS_DIR_TYPE:
            dir_block_start, dir_block_off = dir_writer.current_pos()
            dir_raw = bytearray()

            # Group consecutive sorted children sharing start_block and int16 inode delta
            i = 0
            children = node.children
            while i < len(children):
                first = children[i]
                grp_start_blk = (first.inode_ref >> 16) & 0xFFFFFFFF
                grp_base_ino = first.inode_num
                grp: list[Node] = [first]
                i += 1
                while i < len(children) and len(grp) < 256:
                    nxt = children[i]
                    nxt_blk = (nxt.inode_ref >> 16) & 0xFFFFFFFF
                    delta = nxt.inode_num - grp_base_ino
                    if nxt_blk != grp_start_blk or delta < -32768 or delta > 32767:
                        break
                    grp.append(nxt)
                    i += 1

                dir_raw.extend(struct.pack("<III", len(grp) - 1, grp_start_blk, grp_base_ino))
                for ch in grp:
                    name_b = ch.name.encode("utf-8")
                    ent_off = ch.inode_ref & 0xFFFF
                    ino_delta = ch.inode_num - grp_base_ino
                    dir_raw.extend(struct.pack("<HhHH", ent_off, ino_delta, ch.kind, len(name_b) - 1))
                    dir_raw.extend(name_b)

            if dir_raw:
                dir_writer.write(bytes(dir_raw))

            subdir_count = sum(1 for c in children if c.kind == SQUASHFS_DIR_TYPE)
            dir_size_field = len(dir_raw) + 3
            if dir_size_field > 0xFFFF:
                raise ValueError(f"Directory too large for basic dir inode: {node.path}")

            node.inode_ref = inode_writer.current_ref()
            hdr = struct.pack(
                "<HHHHIIIIHHI",
                SQUASHFS_DIR_TYPE,
                node.mode,
                0,
                0,
                FIXED_MTIME,
                node.inode_num,
                dir_block_start,
                2 + subdir_count,
                dir_size_field,
                dir_block_off,
                node.parent_inode_num,
            )
            inode_writer.write(hdr)

    inode_bytes = inode_writer.finish()
    dir_bytes = dir_writer.finish()

    # 3. ID table (1 UID/GID = 0)
    id_writer = MetaWriter()
    id_writer.write(struct.pack("<I", 0))
    id_meta_bytes = id_writer.finish()

    inode_table_start = data_base_offset + len(data_region)
    directory_table_start = inode_table_start + len(inode_bytes)
    id_meta_offset = directory_table_start + len(dir_bytes)
    id_table_start = id_meta_offset + len(id_meta_bytes)
    id_ptr_bytes = struct.pack("<Q", id_meta_offset)
    bytes_used = id_table_start + len(id_ptr_bytes)

    superblock = struct.pack(
        "<IIIIIHHHHHHQQQQQQQQ",
        SQUASHFS_MAGIC,
        len(nodes),
        FIXED_MTIME,
        BLOCK_SIZE,
        0,  # fragments
        ZLIB_COMPRESSION,
        BLOCK_LOG,
        SUPER_FLAGS,
        1,  # no_ids
        4,  # s_major
        0,  # s_minor
        root.inode_ref,
        bytes_used,
        id_table_start,
        INVALID_BLK,  # xattr_id_table_start
        inode_table_start,
        directory_table_start,
        id_meta_offset,  # fragment_table_start marks exact end of directory_table when fragments == 0
        INVALID_BLK,  # export_table_start
    )
    assert len(superblock) == 96

    out_file.parent.mkdir(parents=True, exist_ok=True)
    with out_file.open("wb") as f:
        f.write(superblock)
        f.write(data_region)
        f.write(inode_bytes)
        f.write(dir_bytes)
        f.write(id_meta_bytes)
        f.write(id_ptr_bytes)
        pad = (-bytes_used) % 4096
        if pad:
            f.write(b"\x00" * pad)


def main() -> None:
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <source_dir> <output.sqfs>", file=sys.stderr)
        sys.exit(2)
    src = Path(sys.argv[1]).resolve()
    dst = Path(sys.argv[2]).resolve()
    if not src.is_dir():
        print(f"Error: {src} is not a directory", file=sys.stderr)
        sys.exit(1)
    build_squashfs(src, dst)


if __name__ == "__main__":
    main()
