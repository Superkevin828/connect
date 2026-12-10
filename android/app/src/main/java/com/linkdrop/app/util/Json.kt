package com.linkdrop.app.util

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject

object LdJson {
    val format = Json {
        ignoreUnknownKeys = true
        encodeDefaults = true
        explicitNulls = false
        prettyPrint = false
    }

    fun header(
        type: String,
        block: kotlinx.serialization.json.JsonObjectBuilder.() -> Unit = {},
    ): JsonObject = kotlinx.serialization.json.buildJsonObject {
        put("type", kotlinx.serialization.json.JsonPrimitive(type))
        put("v", kotlinx.serialization.json.JsonPrimitive(Protocol.VERSION))
        block()
    }
}
