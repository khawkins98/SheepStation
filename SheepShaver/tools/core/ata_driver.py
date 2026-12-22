#!/usr/bin/env python3
"""Build and expose NewSheep's clean-room 68k ATA boot driver (#365).

Crafting uses the embedded, source-identified payload and needs no assembler.
`assemble()` is the reproducibility gate: CI and developers with a GNU m68k
toolchain rebuild the bytes from ata-driver/atadisk.s and compare them exactly.
"""

import base64
import hashlib
import shutil
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path


BS = 512
SOURCE = Path(__file__).resolve().parents[1] / "ata-driver" / "atadisk.s"
DRIVER_GESTALT_ENABLE_MASK = 0x0004
LEGACY_DCE_FLAGS = 0x6F20
INSTALLED_DCE_FLAGS = LEGACY_DCE_FLAGS | DRIVER_GESTALT_ENABLE_MASK

# Generated only from SOURCE. Keeping a compressed stdlib-only payload makes
# donor-free crafting portable; the source-to-byte test prevents binary drift.
_DRIVER_B85 = """
c-rk%T}%{L6#ixyXGc1rh=9aU9VfVubwMO*2n92<AmWINf||w$J1guCSd?*f(QY<zQLCWV7~_L&j4@4P4AO-7(DcDHv`^}T@vk<u
wk$Ta*0gF(<HN=>J$JzR6Km6Fxs#l8?z!ild(L<6xnlyO!OfR0o4_NyhNIz^9i#q9se`F?wQ0#;an`v&+*@%Lk|aX1vT2r2+VjM-
Njo_N{*w^6orV?xXY1*VA{*sZo`;{-xSDn9cCOIXr0TVw8`RB!(Px3vd@GF)iC5}r{-Lk8yt=E1`Hu*^Htf8uL0F#l+*5=0oWMsb
&pD5`gXTXf!q8**e;9fz0SOsKmFKV}lFT8)r9us(nM>22gln1g-H_zRB)kz}R!Q)xA3~`PZ;g(e2Aybb4fB*=li+{?q8z4|uELDc
dZ;y>kl}M9_eN1s<x#KHHR#D6{T{><!RERz;vP8+X9LAmKPQM>H+reON=(li;<KCXJ12^oR3kc#;y>>^&SQ~@L_a{z?0OU|h>Mp{
?roZz+5bn`GCIWv+5?ke2H$qDbH%|+b>#_oPRwPeiO0itUG32Z&6MrCCT}0%lYrwi4(}KZ#+IeUL|}C{N7+Y0fK8s-<y9+|M@)G@
x9v`pN2=w4@VgE5m>;Q-J6nLt2+J=|CbZiWhL@fe1DA)C0Z6l0_5#s&AkC|V+`PJsu#@-F1<}@LHShX-Z`a4hYD=&YjM+DXv472%
L(YPP0_3u+XD5KEy(nay2j<UiMCG_#?b<HQtA(Lvr1}=<Xk?syJcl=FEv1O5Ub5tVm3AUeN04?XXnGz)%37BDU5}c@+cz1e!B}m2
QhQ*^i!m-uOV$5B&Zkij7O6bVjpMhcaj+;N1y5p#WJ$U3SW<0TxSewr+*mwa<i~BcLIk*D{7qqxRHm=e>pHf)2Zm@-2Xc*lRsrQy
g8V~q;bd4Ij0?xwM0Wqb84AW&mzFg6mWJS5^BcxN>ZFB%0hIXtDDsvfTNQWi;(I7ehk8&k_RxAxg&!iX!;y9HRsqorS`&;i@WipG
IveqFQ(RQ7Ag)AV#D$88pq61qYX7bM*L%F3P)fwqfm;XU-4wagDwePuoFZXl-%tBqS^p)3>L#c!!F3to8lc+O{YT}?puSN1#V@J+
4Alqi%+5&eRYKzGXUIO*<K2MDZ@;>}+Z?|OWR-91iNINCX4x<^?Q^DRU!>J*tcy(W4+z;sg!**q3XV`KB(7V55Jo$xBH*&e*Cvq+
;-a;JsK)}<5T8Q)2Jvachlm#t|JuG!|B_p*TKvXg2f|o)^H-kjZhk0yS7}t2lV!i*V--O^$;V|Md+Er_QNO`Fyb9;%F(%yu_iq0F
B2o+ob{1h_EJ^dd>~-U{7CkTr8Q1B4k>5wAI*a^>916{XSsUOb&N63caO-nuSN_7}KloiE{4O>QCkQ`o@Ckk){8i;5c4!<iiL%Hi
KF3ms`e{Y6@6nE^*I0Z9h0)CU-?NNJvvvv1m8o*FI~?6&1?6O0xO=PBEGIiQZH-uK<m8t3H?>-8<>dOVuC3NOTJMfV$opYAxviru
Owt)SX~&`#NvGswctg0Aq?7JxLNUV%5D49e#fdi7a!kHmoCs|VDXx5@nEemNY%bEBQf*{&Bfab+tbFjX&Vn=2H`15vq5ld!L(Gcq
tE*4;6l?C@!_V%0)?#cQJ7e6kJ#gCPCPkM)ACp%Z?Z~&3z$wB874!}qj^lV(I}^u|wklQ~u<G~~stU7NlE#;;lIU*H2Tx;$l{sF^
KTYY0HC2qa&y7_IqJ1YAo6C`BQQ|P!$}+SrKA_Fh==GQxjE&9InR6?p$H7=Iysf1@9JZC#&Twc`X|$_rqe3s1(iZKYA~CR>3y?4|
CdR~=7_Y(j8+Tkrr2
"""
_DRIVER = zlib.decompress(base64.b85decode("".join(_DRIVER_B85.split())))

DRIVER_SHA256 = "1af997c2e06718a288c107fccf83afb9e5c9ff4c2e229d43652054b6eca06aba"


# Append only, current last (#70). The original refresh allowlist is in
# archive PR order #560, #366, #386, #437. Only these exact source-built
# identities qualify. Other drivers can have private metadata or loader rules.
PADDED_IDENTITIES = (
    "b1f2e481fd76384cd724d68835adaf1474b977292e68f1b70f7988cb0bad2391",
    "0933421884fa457ac889a77020faa5d465c5dd7e4a954b181b7a07feec6ab91e",
    "d304341d824edfdf6da12be4d1708ca44a78ab5442bfb9982e969de548e60767",
    "bdc8c141eea900a7458aacbf85cb01f59a7862f6bbf3a626e6c4b3594061567a",
    "51051b20d60f240f6c5921ebcb1e54f8f91e58d4dd0c2de83f8de89735ea6f82",
)

# A retired digest stays in PADDED_IDENTITIES for inspection and copy upgrades.
# Retire by exact digest so changing the order cannot retire another release.
COPY_ONLY_IDENTITIES = frozenset()


def driver_image():
    """Return the exact unpadded payload and verify its committed identity."""
    actual = hashlib.sha256(_DRIVER).hexdigest()
    if actual != DRIVER_SHA256:
        raise RuntimeError(f"embedded ATA driver identity drift: {actual}")
    return _DRIVER


def padded_driver_image():
    """Return the block-sized image checksummed and loaded by `.ATALoad`."""
    image = driver_image()
    return image.ljust((len(image) + BS - 1) // BS * BS, b"\0")


def startlib_admits_driver_gestalt(dce_flags):
    """Replay StartLib's exact dCtlFlags bit-2 capability predicate."""
    return bool(dce_flags & DRIVER_GESTALT_ENABLE_MASK)


def _tool(*names):
    for name in names:
        path = shutil.which(name)
        if path:
            return path
    return None


def assembler_available():
    return bool(
        _tool("m68k-elf-as", "m68k-linux-gnu-as")
        and _tool("m68k-elf-ld", "m68k-linux-gnu-ld")
        and _tool("m68k-elf-objcopy", "m68k-linux-gnu-objcopy")
    )


def assemble():
    """Rebuild SOURCE with GNU binutils and return its raw bytes."""
    assembler = _tool("m68k-elf-as", "m68k-linux-gnu-as")
    linker = _tool("m68k-elf-ld", "m68k-linux-gnu-ld")
    objcopy = _tool("m68k-elf-objcopy", "m68k-linux-gnu-objcopy")
    if not all((assembler, linker, objcopy)):
        raise RuntimeError(
            "GNU m68k binutils not found (need m68k-elf-* or m68k-linux-gnu-*)"
        )
    with tempfile.TemporaryDirectory(prefix="newsheep-ata-driver-") as tmp:
        tmp = Path(tmp)
        obj = tmp / "atadisk.o"
        elf = tmp / "atadisk.elf"
        binary = tmp / "atadisk.bin"
        subprocess.run(
            [assembler, "--bitwise-or", "-m68020", "-o", obj, SOURCE],
            check=True,
            timeout=60,
        )
        subprocess.run([linker, "-Ttext=0", "--entry=0", "-o", elf, obj], check=True, timeout=60)
        subprocess.run([objcopy, "-O", "binary", elf, binary], check=True, timeout=60)
        return binary.read_bytes()


def inspect_driver(image):
    """Return structural facts pinned by the offline acceptance tests."""
    name = b"\x08.ATADisk"
    name_at = image.find(name)
    if name_at < 18:
        raise ValueError("standard .ATADisk driver header not found")
    header = name_at - 18
    flags = struct.unpack_from(">H", image, header)[0]
    offsets = struct.unpack_from(">5H", image, header + 8)
    return {
        "primary_entry": 0,
        "secondary_entry": 8,
        "header": header,
        "name": ".ATADisk",
        "read": bool(flags & 0x0100),
        "write": bool(flags & 0x0200),
        "control": bool(flags & 0x0400),
        "status": bool(flags & 0x0800),
        **{
            key: header + offset
            for key, offset in zip(
                ("open", "prime", "control", "status", "close"), offsets
            )
        },
    }
