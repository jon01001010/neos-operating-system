/* hid_keymap.c — translate USB HID usage codes to ASCII.
 *
 * Standard US layout. HID usage codes are documented in HID Usage
 * Tables (Keyboard/Keypad page 0x07). We only translate the common
 * printable + a few control keys; anything else returns 0.
 *
 * Modifier byte from the HID report:
 *   bit 0  Left  Ctrl   bit 1  Left  Shift
 *   bit 2  Left  Alt    bit 3  Left  GUI
 *   bit 4  Right Ctrl   bit 5  Right Shift
 *   bit 6  Right Alt    bit 7  Right GUI
 */
#include "hid_keymap.h"
#include <stdint.h>

static const char k_unshift[128] = {
    [0x04]='a',[0x05]='b',[0x06]='c',[0x07]='d',[0x08]='e',[0x09]='f',
    [0x0A]='g',[0x0B]='h',[0x0C]='i',[0x0D]='j',[0x0E]='k',[0x0F]='l',
    [0x10]='m',[0x11]='n',[0x12]='o',[0x13]='p',[0x14]='q',[0x15]='r',
    [0x16]='s',[0x17]='t',[0x18]='u',[0x19]='v',[0x1A]='w',[0x1B]='x',
    [0x1C]='y',[0x1D]='z',
    [0x1E]='1',[0x1F]='2',[0x20]='3',[0x21]='4',[0x22]='5',
    [0x23]='6',[0x24]='7',[0x25]='8',[0x26]='9',[0x27]='0',
    [0x28]='\n',  /* Enter */
    [0x29]=0x1B,  /* Esc  */
    [0x2A]='\b',  /* Backspace */
    [0x2B]='\t',  /* Tab  */
    [0x2C]=' ',   /* Space */
    [0x2D]='-', [0x2E]='=',
    [0x2F]='[', [0x30]=']',
    [0x31]='\\',
    [0x33]=';', [0x34]='\'',
    [0x35]='`',
    [0x36]=',', [0x37]='.', [0x38]='/',
};

static const char k_shifted[128] = {
    [0x04]='A',[0x05]='B',[0x06]='C',[0x07]='D',[0x08]='E',[0x09]='F',
    [0x0A]='G',[0x0B]='H',[0x0C]='I',[0x0D]='J',[0x0E]='K',[0x0F]='L',
    [0x10]='M',[0x11]='N',[0x12]='O',[0x13]='P',[0x14]='Q',[0x15]='R',
    [0x16]='S',[0x17]='T',[0x18]='U',[0x19]='V',[0x1A]='W',[0x1B]='X',
    [0x1C]='Y',[0x1D]='Z',
    [0x1E]='!',[0x1F]='@',[0x20]='#',[0x21]='$',[0x22]='%',
    [0x23]='^',[0x24]='&',[0x25]='*',[0x26]='(',[0x27]=')',
    [0x28]='\n',[0x29]=0x1B,[0x2A]='\b',[0x2B]='\t',[0x2C]=' ',
    [0x2D]='_', [0x2E]='+',
    [0x2F]='{', [0x30]='}',
    [0x31]='|',
    [0x33]=':', [0x34]='"',
    [0x35]='~',
    [0x36]='<', [0x37]='>', [0x38]='?',
};

int hid_to_ascii(int hid_code, int modifier) {
    if (hid_code < 0 || hid_code >= 128) return 0;
    int shift = (modifier & 0x22) != 0;   /* L/R Shift */
    int ctrl  = (modifier & 0x11) != 0;   /* L/R Ctrl */
    char c = shift ? k_shifted[hid_code] : k_unshift[hid_code];
    if (c == 0) return 0;
    if (ctrl && c >= 'a' && c <= 'z') return c - 'a' + 1;   /* Ctrl-letter */
    if (ctrl && c >= 'A' && c <= 'Z') return c - 'A' + 1;
    return (unsigned char)c;
}
