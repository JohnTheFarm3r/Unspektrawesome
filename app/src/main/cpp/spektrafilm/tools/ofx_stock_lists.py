"""Shared OFX stock ordering for the self-contained native plugin build.

The leading entries of ``FILMS`` and ``PAPERS`` are frozen: the film and paper
number is baked into saved states, custom profiles, exported JPEG/XMP metadata
and LensProfile archives. Never reorder or remove an entry that has shipped -
append new stocks at the end, in the groups below, so an old profile keeps
opening on the stock it was created with.
"""

from __future__ import annotations


DEFAULT_FILM_STOCK = "kodak_portra_400"
DEFAULT_PAPER_STOCK = "kodak_portra_endura"

# --- frozen, shipped film order (indices 0-20) ------------------------------
_LEGACY_FILM_ORDER = (
    "kodak_ektar_100",
    "kodak_portra_160",
    "kodak_portra_400",
    "kodak_portra_800",
    "kodak_portra_800_push1",
    "kodak_portra_800_push2",
    "kodak_gold_200",
    "kodak_ultramax_400",
    "kodak_vision3_50d",
    "kodak_vision3_250d",
    "kodak_verita_200d",
    "kodak_vision3_200t",
    "kodak_vision3_500t",
    "fujifilm_pro_400h",
    "fujifilm_c200",
    "fujifilm_xtra_400",
    "kodak_ektachrome_100",
    "kodak_kodachrome_64",
    "fujifilm_velvia_100",
    "fujifilm_provia_100f",
    "kodak_trix",
)

# --- frozen, shipped paper order (indices 0-7) ------------------------------
_LEGACY_PAPER_ORDER = (
    "kodak_endura_premier",
    "kodak_ultra_endura",
    "kodak_ektacolor_edge",
    "kodak_supra_endura",
    "kodak_portra_endura",
    "fujifilm_crystal_archive_typeii",
    "kodak_2383",
    "kodak_2393",
)

# --- appended in the second stock expansion ---------------------------------
# Black-and-white negative films. Single-emulsion ("channel_model": "bw") and
# therefore rendered without the print stage, like kodak_trix above.
_BW_NEGATIVE_FILMS = (
    "fujifilm_acros_100_ii",
    "ilford_delta_3200",
    "ilford_fp4_plus",
    "ilford_hp5_plus",
    "kodak_doublex",
    "kodak_tmax_100",
)

# Colour negative still films.
_COLOR_NEGATIVE_FILMS = (
    "agfa_portrait_xps_160",
    "cinestill_400d",
    "cinestill_800t",
    "fujifilm_pro_160c",
    "fujifilm_pro_160ns",
    "fujifilm_pro_160s",
    "fujifilm_pro_800z",
    "fujifilm_reala_100",
    "fujifilm_reala_ace",
    "fujifilm_superia_1600",
    "fujifilm_superia_200",
    "fujifilm_true_definition_400",
    "kodak_exr_100t",
    "kodak_kodacolor_100",
    "kodak_portra_400nc",
    "kodak_portra_400vc",
    "konica_professional_160",
    "lomography_color_100",
    "lomography_lomochrome_metropolis",
    "lomography_lomochrome_turquoise",
)

# Colour reversal (slide) films. The camera look picker shows these in their own
# section, and they are viewed as the slide itself, without a print.
_COLOR_POSITIVE_FILMS = (
    "agfa_agfachrome_100",
    "agfa_agfachrome_200",
    "agfa_agfachrome_50",
    "fujifilm_64t_type_ii",
    "fujifilm_astia_100f",
    "fujifilm_provia_400f",
    "fujifilm_provia_400x",
    "fujifilm_sensia_100",
    "fujifilm_sensia_200",
    "fujifilm_sensia_400",
    "fujifilm_velvia_50",
    "fujifilm_velvia_100f",
    "kodak_kodachrome_200",
    "kodak_kodachrome_25",
)

# Motion-picture colour negatives.
_CINE_NEGATIVE_FILMS = (
    "fujifilm_eterna_250",
    "fujifilm_eterna_250d",
    "fujifilm_eterna_400",
    "fujifilm_eterna_500",
    "fujifilm_eterna_vivid_160",
    "fujifilm_eterna_vivid_250d",
    "fujifilm_eterna_vivid_500",
    "fujifilm_f64d",
    "fujifilm_reala_500d",
)

# Stocks outside the usual families: infrared, aerial and creative emulsions.
_SPECIAL_FILMS = (
    "fotufilm_infrared_color",
    "harman_phoenix_200",
    "kodak_aerochrome_1443",
    "kodak_aerocolor_2460",
)

# Colour print stocks: motion-picture print film and Agfa/Fujifilm release
# prints, exposed from a colour negative through the enlarger like the RA-4
# papers above.
_COLOR_PRINT_STOCKS = (
    "agfa_print_cp30",
    "fujifilm_eterna_cp_3513di",
    "fujifilm_eterna_cp_3514di",
    "fujifilm_eterna_cp_3521xd",
    "fujifilm_eterna_cp_3523xd",
    "kodak_2302",
)


FILMS = (
    list(_LEGACY_FILM_ORDER)
    + list(_BW_NEGATIVE_FILMS)
    + list(_COLOR_NEGATIVE_FILMS)
    + list(_COLOR_POSITIVE_FILMS)
    + list(_CINE_NEGATIVE_FILMS)
    + list(_SPECIAL_FILMS)
)
PAPERS = list(_LEGACY_PAPER_ORDER) + list(_COLOR_PRINT_STOCKS)

DEFAULT_FILM_INDEX = FILMS.index(DEFAULT_FILM_STOCK)
DEFAULT_PAPER_INDEX = PAPERS.index(DEFAULT_PAPER_STOCK)


def film_kind(stock: str) -> str:
    """Kind label for the look picker's stock header."""
    if stock in _BW_NEGATIVE_FILMS or stock == "kodak_trix":
        return "B&W reversal" if stock == "kodak_trix" else "B&W negative"
    if stock in _COLOR_POSITIVE_FILMS or stock in _LEGACY_FILM_ORDER[16:20]:
        return "Color reversal"
    if stock in _CINE_NEGATIVE_FILMS or stock in _LEGACY_FILM_ORDER[8:13]:
        return "Motion picture negative"
    if stock in _SPECIAL_FILMS:
        return "Special"
    return "Color negative"


__all__ = [
    "DEFAULT_FILM_INDEX",
    "DEFAULT_FILM_STOCK",
    "DEFAULT_PAPER_INDEX",
    "DEFAULT_PAPER_STOCK",
    "FILMS",
    "PAPERS",
    "film_kind",
]
