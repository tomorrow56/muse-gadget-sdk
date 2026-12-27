from pathlib import Path
import shutil
import subprocess
import sys


def prepare(source, output):
    source, output = Path(source), Path(output)
    revision = subprocess.check_output(['git', '-C', str(source), 'rev-parse', 'HEAD'], text=True).strip()
    if revision != 'f3df891e3099fb443c7d1de8a36fb1a0d24f880e':
        raise SystemExit('Unsupported Nofrendo revision')
    changes = subprocess.check_output(['git', '-C', str(source), 'status', '--porcelain', '--untracked-files=all', '--', 'src', 'COPYING.LGPL'], text=True)
    if changes:
        raise SystemExit('Use a clean pinned Nofrendo source checkout')
    shutil.copytree(source / 'src', output, dirs_exist_ok=True)
    shutil.copyfile(source / 'COPYING.LGPL', output / 'COPYING.LGPL')
    header = output / 'pcx.h'
    text = header.read_text()
    if 'typedef struct pcxheader_s' not in text or '} pcxheader_t;' not in text:
        raise SystemExit('Unexpected upstream PCX structure')
    text = text.replace(' __PACKED__;', ';').replace('} pcxheader_t;', '} __PACKED__ pcxheader_t;\n_Static_assert(sizeof(pcxheader_t) == 128, "PCX header layout changed");')
    header.write_text(text)
    snss = output / 'libsnss/libsnss.c'
    text = snss.read_text()
    old = 'strncpy(&headerBytes[0], header->tag, TAG_LENGTH);'
    if text.count(old) != 1:
        raise SystemExit('Unexpected upstream SNSS tag writer')
    snss.write_text(text.replace(old, 'memcpy(&headerBytes[0], header->tag, TAG_LENGTH);'))
    rom = output / 'nes/nes_rom.c'
    text = rom.read_text()
    for destination, origin in (
        ('fn', 'rominfo->filename'), ('filename', 'rominfo->filename'),
        ('romname', 'rominfo->filename'), ('romname', 'strrchr(rominfo->filename, PATH_SEP) + 1'),
    ):
        old = f'strncpy({destination}, {origin}, PATH_MAX);'
        if old not in text:
            raise SystemExit('Unexpected upstream ROM filename copy')
        text = text.replace(old, f'strlcpy({destination}, {origin}, sizeof({destination}));')
    rom.write_text(text)
    state = output / 'nes/nesstate.c'
    text = state.read_text()
    old = 'strncpy(fn, machine->rominfo->filename, PATH_MAX - 4);'
    if text.count(old) != 2:
        raise SystemExit('Unexpected upstream state filename copies')
    state.write_text(text.replace(old, 'strlcpy(fn, machine->rominfo->filename, sizeof(fn) - 4);'))
    ppu = output / 'nes/nes_ppu.c'
    text = ppu.read_text()
    for case in (4, 2, 1):
        old = f'      ppu.page[page_num++] = location;\n   case {case}:'
        if text.count(old) != 1:
            raise SystemExit('Unexpected upstream PPU page switch')
        text = text.replace(old, f'      ppu.page[page_num++] = location;\n      __attribute__((fallthrough));\n   case {case}:')
    ppu.write_text(text)
    video = output / 'vid_drv.c'
    text = video.read_text()
    old = 'primary_buffer = bmp_create(width, height, 0);'
    if text.count(old) != 1:
        raise SystemExit('Unexpected upstream primary framebuffer allocation')
    text = text.replace(old, 'primary_buffer = bmp_create(width, height, 8);')
    for case in range(7, 0, -1):
        old = f'         case {case}:'
        if text.count(old) != 1:
            raise SystemExit('Unexpected upstream video transfer switch')
        text = text.replace(old, '         __attribute__((fallthrough)); ' + chr(92) + '\n' + old)
    video.write_text(text)
    machine = output / 'nes/nes.c'
    text = machine.read_text()
    old = '      gui_frame(false);\n      return;'
    if text.count(old) != 1:
        raise SystemExit('Unexpected upstream skipped-frame input path')
    machine.write_text(text.replace(old, '      gui_frame(false);\n      osd_getinput();\n      return;'))


if __name__ == '__main__':
    prepare(*sys.argv[1:])
