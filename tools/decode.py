#!/usr/bin/env python3
"""Decoder for captured Computherm Q3RF sessions (sigrok .sr, channel D0 = DATA).

Usage:
    python3 decode.py pair.sr            # decode every session in the capture
    python3 decode.py pair.sr --channel 1  # channel other than D0
    python3 decode.py pair.sr --raw      # also print the decoded bit stream

Protocol (see docs/protocol.md): one session = wake-up (alternating pulses)
-> N x CMD (5 B, ~400 us/unit) -> M x CCMD (7 B, ~225 us/unit).
A bit is encoded by the HIGH duration: 1 unit = 0, 2 units = 1.
"""

from __future__ import annotations

import argparse
import re
import sys
import zipfile
from dataclasses import dataclass

# Blocks (wake-up, each CMD and CCMD repeat) are separated by LOW >= 1.0 ms.
# NOTE: inside CMD a LOW of 2 units = 805 us is normal, so 700 us would split it.
MEDZERA_BLOK_US = 1_000.0
MEDZERA_RELACIA_US = 20_000.0
# A pulse longer than this multiple of the unit is preamble, not a data bit.
PREAMBULA_NASOBOK = 2.5
# A block needs at least this many pulses to be considered (CMD has 40 bits).
MIN_IMPULZOV = 8


@dataclass
class Blok:
    """A contiguous group of pulses delimited by a long gap."""

    zaciatok_us: float
    behy: list[tuple[int, float]]  # (level 0/1, length in us)

    @property
    def impulzov(self) -> int:
        return sum(1 for uroven, _ in self.behy if uroven == 1)

    @property
    def jednotka_us(self) -> float:
        """Unit = the shortest HIGH pulse in the block (the median is misleading)."""
        vysoke = [dlzka for uroven, dlzka in self.behy if uroven == 1]
        return min(vysoke) if vysoke else 0.0


def nacitaj_vzorky(cesta: str, kanal: int) -> tuple[list[int], float]:
    """Returns (channel bits, sample rate in Hz) from a sigrok .sr archive."""
    with zipfile.ZipFile(cesta) as z:
        meta = z.read("metadata").decode()
        m = re.search(r"samplerate\s*=\s*([\d.]+)\s*(\w*)", meta)
        if not m:
            raise SystemExit(f"{cesta}: samplerate missing from metadata")
        nasobok = {"": 1, "Hz": 1, "kHz": 1_000, "MHz": 1_000_000}[m.group(2)]
        frekvencia = float(m.group(1)) * nasobok

        suborov = sorted(
            (n for n in z.namelist() if re.fullmatch(r"logic-\d+-\d+", n)),
            key=lambda n: int(n.rsplit("-", 1)[1]),
        )
        if not suborov:
            raise SystemExit(f"{cesta}: archive contains no data (logic-*)")
        data = b"".join(z.read(n) for n in suborov)

    maska = 1 << kanal
    return [1 if b & maska else 0 for b in data], frekvencia


def behy_z_bitov(bity: list[int], frekvencia: float) -> list[tuple[int, float, float]]:
    """Run-length encoding: list of (level, length in us, start in us)."""
    if not bity:
        return []
    na_us = 1_000_000.0 / frekvencia
    vysledok: list[tuple[int, float, float]] = []
    zaciatok = 0
    for i in range(1, len(bity) + 1):
        if i == len(bity) or bity[i] != bity[zaciatok]:
            vysledok.append((bity[zaciatok], (i - zaciatok) * na_us, zaciatok * na_us))
            zaciatok = i
    return vysledok


def rozdel_na_bloky(behy: list[tuple[int, float, float]]) -> list[list[Blok]]:
    """Splits the run into sessions and those into blocks (wake-up / CMD / CCMD)."""
    relacie: list[list[Blok]] = []
    aktualna: list[Blok] = []
    blok: list[tuple[int, float]] = []
    blok_zaciatok = 0.0

    def uzavri_blok() -> None:
        nonlocal blok
        if blok:
            kandidat = Blok(blok_zaciatok, blok)
            if kandidat.impulzov >= MIN_IMPULZOV:
                aktualna.append(kandidat)
            blok = []

    def uzavri_relaciu() -> None:
        nonlocal aktualna
        uzavri_blok()
        if aktualna:
            relacie.append(aktualna)
        aktualna = []

    for uroven, dlzka, zaciatok in behy:
        if uroven == 0 and dlzka >= MEDZERA_RELACIA_US:
            uzavri_relaciu()
            continue
        if uroven == 0 and dlzka >= MEDZERA_BLOK_US:
            uzavri_blok()
            continue
        if not blok:
            blok_zaciatok = zaciatok
        blok.append((uroven, dlzka))

    uzavri_relaciu()
    return relacie


def dekoduj_blok(blok: Blok) -> tuple[int, str, bytes | None]:
    """Returns (preamble pulses, bit stream, bytes).

    The preamble is a leading run of HIGH pulses longer than PREAMBULA_NASOBOK
    units: CMD uses 5 units, CCMD 3 + 3. Data bits are 1 or 2 units long,
    so they can be told apart from the preamble by duration.
    """
    jednotka = blok.jednotka_us
    if jednotka <= 0:
        return 0, "", None

    vysoke = [dlzka for uroven, dlzka in blok.behy if uroven == 1]
    preambula = 0
    while preambula < len(vysoke) and vysoke[preambula] > PREAMBULA_NASOBOK * jednotka:
        preambula += 1

    bity = "".join("1" if d > 1.5 * jednotka else "0" for d in vysoke[preambula:])

    # Some frames have a preamble made of one-bits, which cannot be told
    # apart from data by duration. Strip them so the length lands on whole
    # bytes and on a known frame size (40 = CMD, 56 = CCMD).
    for ciel in (56, 40):
        if len(bity) > ciel and set(bity[: len(bity) - ciel]) == {"1"}:
            preambula += len(bity) - ciel
            bity = bity[-ciel:]
            break
    else:
        if len(bity) % 8 == 1 and bity[0] == "1":
            preambula += 1
            bity = bity[1:]

    if not bity or len(bity) % 8:
        return preambula, bity, None
    return preambula, bity, bytes(int(bity[i : i + 8], 2) for i in range(0, len(bity), 8))


def kontrolny_sucet_sedi(bajty: bytes) -> bool:
    """In CMD, byte 5 = XOR of the first four (verified on ON, OFF and pairing)."""
    if len(bajty) != 5:
        return False
    sucet = 0
    for b in bajty[:4]:
        sucet ^= b
    return sucet == bajty[4]


def typ_bloku(blok: Blok, bajtov: int | None) -> str:
    jednotka = blok.jednotka_us
    if blok.impulzov >= 20 and jednotka > 380 and bajtov != 5:
        return "WAKE"
    if bajtov is None:
        return "?"
    if bajtov == 5:
        return "CMD"
    if bajtov == 7:
        return "CCMD"
    return f"{bajtov}B"


def main() -> int:
    p = argparse.ArgumentParser(description="Computherm Q3RF decoder (.sr)")
    p.add_argument("subor", nargs="+")
    p.add_argument("--channel", type=int, default=0, help="channel number, default 0 (D0)")
    p.add_argument("--raw", action="store_true", help="also print the decoded bit stream")
    args = p.parse_args()

    for cesta in args.subor:
        bity, frekvencia = nacitaj_vzorky(cesta, args.channel)
        behy = behy_z_bitov(bity, frekvencia)
        relacie = rozdel_na_bloky(behy)
        trvanie = len(bity) / frekvencia

        print(f"\n=== {cesta} ===")
        print(f"  {frekvencia/1000:.0f} kS/s, {trvanie:.2f} s, sessions: {len(relacie)}")
        if not relacie:
            print("  no session found - check the channel, the probe and the trigger")
            continue

        for i, relacia in enumerate(relacie, 1):
            zac = relacia[0].zaciatok_us / 1000.0
            kon = (relacia[-1].zaciatok_us + sum(d for _, d in relacia[-1].behy)) / 1000.0
            print(f"\n  --- session {i}: start {zac:.1f} ms, duration {kon-zac:.0f} ms ---")
            suhrn: dict[str, list[str]] = {}
            for blok in relacia:
                preambula, bitstream, bajty = dekoduj_blok(blok)
                hexa = " ".join(f"{b:02X}" for b in bajty) if bajty else "(not byte-aligned)"
                druh = typ_bloku(blok, len(bajty) if bajty else None)
                kontrola = ""
                if bajty and len(bajty) == 5:
                    kontrola = " XOR-ok" if kontrolny_sucet_sedi(bajty) else " XOR-BAD"
                print(
                    f"    {druh:5} unit {blok.jednotka_us:5.0f} us"
                    f"  preamble {preambula:2}  bits {len(bitstream):3}  {hexa}{kontrola}"
                )
                if args.raw:
                    print(f"          bits: {bitstream}")
                if druh in ("CMD", "CCMD") and bajty:
                    suhrn.setdefault(druh, []).append(hexa)
            for druh, hodnoty in suhrn.items():
                unikatne = sorted(set(hodnoty))
                znacka = "consistent" if len(unikatne) == 1 else "REPEATS DIFFER"
                print(f"    => {druh:4} ×{len(hodnoty)} {znacka}: {' | '.join(unikatne)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
