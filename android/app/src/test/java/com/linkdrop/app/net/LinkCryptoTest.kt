package com.linkdrop.app.net

import org.junit.Assert.assertEquals
import org.junit.Test

class LinkCryptoTest {
    private val uuidA = "11111111-2222-3333-4444-555555555555"
    private val pubA = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="
    private val fpA = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
    private val uuidB = "99999999-8888-7777-6666-555555555501"
    private val pubB = "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB="
    private val fpB = "ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100"

    @Test
    fun pairCodeMatchesUnsignedProtocolVector() {
        assertEquals("950277", LinkCrypto.pairCode(uuidA, pubA, fpA, uuidB, pubB, fpB))
        assertEquals("950277", LinkCrypto.pairCode(uuidB, pubB, fpB, uuidA, pubA, fpA))
    }
}
