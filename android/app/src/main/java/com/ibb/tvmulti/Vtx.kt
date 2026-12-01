package com.ibb.tvmulti

/**
 * Модель VTX. Діапазони частот і рівні потужності — ПРОГРАМНІ обмеження, не паспортні дані.
 * Рівень з'являється в UI як «підтверджений» тільки після RES OK з readback (зберігається на телефоні).
 */
enum class Proto { TRAMP, SMARTAUDIO }

data class PowerCandidate(val raw: Int, val label: String)

data class VtxModel(
    val index: Int,
    val name: String,
    val proto: Proto,
    val band: String,
    val freqMinMhz: Int,
    val freqMaxMhz: Int,
    val powerCandidates: List<PowerCandidate>,
)

val VTX_MODELS: List<VtxModel> = listOf(
    VtxModel(
        index = 0, name = "SPOT DK1/DEC1", proto = Proto.TRAMP, band = "4.5G",
        freqMinMhz = 4200, freqMaxMhz = 4996,
        powerCandidates = listOf(
            PowerCandidate(14, "P14"), PowerCandidate(27, "P27"),
            PowerCandidate(30, "P30"), PowerCandidate(34, "P34"),
        ),
    ),
    VtxModel(1, "RUSH MAX SOLO 5.8G", Proto.SMARTAUDIO, "5.8G", 5645, 5945, emptyList()),
    VtxModel(2, "PEAK THOR T67", Proto.SMARTAUDIO, "5.8G", 5645, 5945, emptyList()),
    VtxModel(3, "iFlight BLITZ 1.2G", Proto.TRAMP, "1.2G", 1080, 1280, emptyList()),
    VtxModel(4, "RUSHFPV 3.3G", Proto.TRAMP, "3.3G", 3300, 3500, emptyList()),
)

/** Стан пристрою, який прислала прошивка рядком STATE. */
data class DeviceState(
    val sel: Int,
    val powered: Boolean,
    val state: String,
    val freq: Int,
    val raw: Int,
    val pit: Boolean,
    val relays: String,
)
