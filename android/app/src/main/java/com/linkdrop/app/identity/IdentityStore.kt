package com.linkdrop.app.identity

import android.content.Context
import android.os.Build
import com.linkdrop.app.util.LdJson
import com.linkdrop.app.util.Protocol
import kotlinx.serialization.decodeFromString
import kotlinx.serialization.encodeToString
import org.bouncycastle.asn1.x500.X500Name
import org.bouncycastle.asn1.x509.BasicConstraints
import org.bouncycastle.asn1.x509.Extension
import org.bouncycastle.asn1.x509.KeyUsage
import org.bouncycastle.cert.jcajce.JcaX509CertificateConverter
import org.bouncycastle.cert.jcajce.JcaX509v3CertificateBuilder
import org.bouncycastle.crypto.generators.Ed25519KeyPairGenerator
import org.bouncycastle.crypto.params.Ed25519KeyGenerationParameters
import org.bouncycastle.crypto.params.Ed25519PrivateKeyParameters
import org.bouncycastle.crypto.params.Ed25519PublicKeyParameters
import org.bouncycastle.crypto.signers.Ed25519Signer
import org.bouncycastle.operator.jcajce.JcaContentSignerBuilder
import java.io.File
import java.math.BigInteger
import java.security.KeyFactory
import java.security.KeyPair
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.PrivateKey
import java.security.SecureRandom
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import java.security.spec.ECGenParameterSpec
import java.security.spec.PKCS8EncodedKeySpec
import java.util.Date
import java.util.UUID
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.TrustManager
import javax.net.ssl.X509TrustManager

class IdentityException(message: String) : Exception(message)

class Identity(
    val uuid: String,
    var name: String,
    val createdAt: Long,
    val ed25519PublicB64: String,
    val ed25519PrivateRaw: ByteArray,
    val tlsFingerprint: String,
    val btMac: String?,
    val tlsPrivateKey: PrivateKey,
    val tlsCertificate: X509Certificate,
    val sslContext: SSLContext,
) {
    fun sign(data: ByteArray): ByteArray {
        val signer = Ed25519Signer()
        signer.init(true, Ed25519PrivateKeyParameters(ed25519PrivateRaw, 0))
        signer.update(data, 0, data.size)
        return signer.generateSignature()
    }

    fun signB64(data: ByteArray): String = Protocol.base64(sign(data))
    fun verifyPeer(publicB64: String, data: ByteArray, signatureB64: String): Boolean =
        verify(publicB64, data, Protocol.base64Decode(signatureB64))
}

fun verify(publicB64: String, data: ByteArray, signature: ByteArray): Boolean = try {
    val publicKey = Ed25519PublicKeyParameters(Protocol.base64Decode(publicB64), 0)
    val verifier = Ed25519Signer()
    verifier.init(false, publicKey)
    verifier.update(data, 0, data.size)
    verifier.verifySignature(signature)
} catch (_: Exception) {
    false
}

class IdentityStore(private val context: Context) {
    private val directory = File(context.filesDir, "identity")
    private val crypto = KeystoreCrypto()
    private val identityFile = File(directory, "identity.json")
    private val edKeyFile = File(directory, "identity_ed25519.enc")
    private val tlsKeyFile = File(directory, "identity_tls.enc")
    private val certFile = File(directory, "identity_tls_cert.pem")

    fun loadOrCreate(preferredName: String): Identity {
        if (!directory.exists()) directory.mkdirs()
        if (!identityFile.exists()) {
            if (directory.listFiles()?.isNotEmpty() == true) {
                throw IdentityException(
                    "identity.json is missing but identity files exist. Reset identity explicitly.",
                )
            }
            return create(preferredName)
        }
        val dto = LdJson.format.decodeFromString<IdentityDto>(identityFile.readText())
        if (!edKeyFile.exists() || !tlsKeyFile.exists() || !certFile.exists()) {
            throw IdentityException(
                "Identity metadata exists but a private key is missing. Reset identity explicitly.",
            )
        }
        val edPrivate = crypto.decrypt(edKeyFile.readBytes())
        if (edPrivate.size != 32) throw IdentityException("corrupt Ed25519 private key")
        val tlsPrivate = KeyFactory.getInstance("EC")
            .generatePrivate(PKCS8EncodedKeySpec(crypto.decrypt(tlsKeyFile.readBytes())))
        val cert = loadCertificate(certFile)
        val fingerprint = Protocol.sha256Hex(cert.encoded)
        if (fingerprint != dto.tlsFingerprint) {
            throw IdentityException("TLS certificate fingerprint does not match identity metadata")
        }
        return Identity(
            uuid = dto.uuid,
            name = dto.name,
            createdAt = dto.createdAt,
            ed25519PublicB64 = dto.ed25519Public,
            ed25519PrivateRaw = edPrivate,
            tlsFingerprint = fingerprint,
            btMac = dto.btMac,
            tlsPrivateKey = tlsPrivate,
            tlsCertificate = cert,
            sslContext = buildSslContext(tlsPrivate, cert),
        )
    }

    fun rename(identity: Identity, newName: String) {
        val clean = newName.trim().take(80).ifEmpty { identity.name }
        identity.name = clean
        val dto = IdentityDto(
            uuid = identity.uuid,
            name = clean,
            createdAt = identity.createdAt,
            ed25519Public = identity.ed25519PublicB64,
            tlsFingerprint = identity.tlsFingerprint,
            btMac = identity.btMac,
        )
        identityFile.writeText(LdJson.format.encodeToString(dto))
    }

    fun reset() {
        directory.listFiles()?.forEach { it.delete() }
        directory.delete()
    }

    private fun create(preferredName: String): Identity {
        val uuid = UUID.randomUUID().toString()
        val name = preferredName.trim().take(80).ifEmpty {
            Build.MODEL?.trim()?.ifEmpty { "Android phone" } ?: "Android phone"
        }
        val edPrivate = generateEd25519Private()
        val edPublic = edPrivate.generatePublicKey()
        val (tlsPair, cert) = generateTlsKeyAndCertificate(uuid)
        val fingerprint = Protocol.sha256Hex(cert.encoded)
        val dto = IdentityDto(
            uuid = uuid,
            name = name,
            createdAt = System.currentTimeMillis() / 1000,
            ed25519Public = Protocol.base64(edPublic.encoded),
            tlsFingerprint = fingerprint,
            btMac = null,
        )
        directory.mkdirs()
        edKeyFile.writeBytes(crypto.encrypt(edPrivate.encoded))
        tlsKeyFile.writeBytes(crypto.encrypt(tlsPair.getPrivate().encoded))
        certFile.writeText(pem(cert))
        identityFile.writeText(LdJson.format.encodeToString(dto))
        return Identity(
            uuid = uuid,
            name = name,
            createdAt = dto.createdAt,
            ed25519PublicB64 = dto.ed25519Public,
            ed25519PrivateRaw = edPrivate.encoded,
            tlsFingerprint = fingerprint,
            btMac = null,
            tlsPrivateKey = tlsPair.getPrivate(),
            tlsCertificate = cert,
            sslContext = buildSslContext(tlsPair.getPrivate(), cert),
        )
    }

    private fun generateEd25519Private(): Ed25519PrivateKeyParameters {
        val generator = Ed25519KeyPairGenerator()
        generator.init(Ed25519KeyGenerationParameters(SecureRandom()))
        return generator.generateKeyPair().getPrivate() as Ed25519PrivateKeyParameters
    }

    private fun generateTlsKeyAndCertificate(uuid: String): Pair<KeyPair, X509Certificate> {
        val generator = KeyPairGenerator.getInstance("EC")
        generator.initialize(ECGenParameterSpec("secp256r1"))
        val pair = generator.generateKeyPair()
        val now = System.currentTimeMillis()
        val subject = X500Name("CN=LinkDrop $uuid")
        val serial = BigInteger(160, SecureRandom()).abs()
        val builder = JcaX509v3CertificateBuilder(
            subject,
            serial,
            Date(now - 86_400_000L),
            Date(now + 10L * 365L * 86_400_000L),
            subject,
            pair.getPublic(),
        )
        builder.addExtension(Extension.basicConstraints, true, BasicConstraints(false))
        builder.addExtension(
            Extension.keyUsage,
            true,
            KeyUsage(KeyUsage.digitalSignature),
        )
        val signer = JcaContentSignerBuilder("SHA256withECDSA").build(pair.getPrivate())
        val cert = JcaX509CertificateConverter().getCertificate(builder.build(signer))
        cert.verify(pair.getPublic())
        return pair to cert
    }

    private fun buildSslContext(privateKey: PrivateKey, cert: X509Certificate): SSLContext {
        val password = "linkdrop".toCharArray()
        val keyStore = KeyStore.getInstance("PKCS12").apply { load(null, null) }
        keyStore.setKeyEntry("identity", privateKey, password, arrayOf(cert))
        val keyManagerFactory = KeyManagerFactory.getInstance(
            KeyManagerFactory.getDefaultAlgorithm(),
        )
        keyManagerFactory.init(keyStore, password)
        val trustAll = object : X509TrustManager {
            override fun checkClientTrusted(chain: Array<X509Certificate>, authType: String) = Unit
            override fun checkServerTrusted(chain: Array<X509Certificate>, authType: String) = Unit
            override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
        }
        return SSLContext.getInstance("TLSv1.2").apply {
            init(keyManagerFactory.keyManagers, arrayOf<TrustManager>(trustAll), SecureRandom())
        }
    }

    private fun loadCertificate(file: File): X509Certificate {
        val factory = CertificateFactory.getInstance("X.509")
        return file.inputStream().use { factory.generateCertificate(it) as X509Certificate }
    }

    private fun pem(cert: X509Certificate): String {
        val encoded = Protocol.base64(cert.encoded).chunked(64).joinToString("\n")
        return "-----BEGIN CERTIFICATE-----\n$encoded\n-----END CERTIFICATE-----\n"
    }
}
