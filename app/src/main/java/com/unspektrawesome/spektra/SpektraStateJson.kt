package com.unspektrawesome.spektra

import org.json.JSONObject

/** Stable JSON envelope for the exact SpektraFilm parameter model. */
internal object SpektraStateJson {
    private const val SCHEMA_VERSION = 6
    // Version 2 states used Hanatos 2026 as the default colour method.
    private const val HANATOS_DEFAULT_SCHEMA_VERSION = 2
    // Versions 2 and 3 left DIR couplers off by default.
    private const val DIR_OFF_DEFAULT_SCHEMA_VERSION = 3
    // Version 4 states used full-strength DIR couplers as the default.
    private const val DIR_FULL_DEFAULT_SCHEMA_VERSION = 4
    // Version 5 states used 0.6 DIR couplers as the default.
    private const val DIR_STRONG_DEFAULT_SCHEMA_VERSION = 5

    fun encode(state: SpektraState): String = JSONObject().apply {
        put("schemaVersion", SCHEMA_VERSION)
        put("revisionId", state.revisionId)
        put("params", state.params.toJsonObject())
    }.toString()

    // Only the live camera state moves to the current defaults (Arctic 2026, DIR couplers on);
    // saved profiles keep their own settings.
    fun decode(json: String, moveOldDefaults: Boolean = false): SpektraState? = runCatching {
        val value = JSONObject(json)
        val version = value.optInt("schemaVersion", -1)
        if (version !in HANATOS_DEFAULT_SCHEMA_VERSION..SCHEMA_VERSION) return null
        val revisionId = value.getLong("revisionId")
        var params = SpektraFilmParams.fromJson(value.optJSONObject("params"))
        if (moveOldDefaults && version == HANATOS_DEFAULT_SCHEMA_VERSION &&
            params.rgbToRawMethod == SpektraFilmParams.RGB_TO_RAW_HANATOS_2026) {
            params = params.copy(rgbToRawMethod = SpektraFilmParams.RGB_TO_RAW_ARCTIC_2026)
        }
        if (moveOldDefaults && version <= DIR_OFF_DEFAULT_SCHEMA_VERSION && params.dirCouplersAmount == 0f) {
            params = params.copy(dirCouplersAmount = SpektraFilmParams.DEFAULT_DIR_COUPLERS_AMOUNT)
        }
        if (moveOldDefaults && version == DIR_FULL_DEFAULT_SCHEMA_VERSION && params.dirCouplersAmount == 1f) {
            params = params.copy(dirCouplersAmount = SpektraFilmParams.DEFAULT_DIR_COUPLERS_AMOUNT)
        }
        if (moveOldDefaults && version == DIR_STRONG_DEFAULT_SCHEMA_VERSION && params.dirCouplersAmount == .6f) {
            params = params.copy(dirCouplersAmount = SpektraFilmParams.DEFAULT_DIR_COUPLERS_AMOUNT)
        }
        SpektraState(revisionId = revisionId, params = params)
    }.getOrNull()
}
