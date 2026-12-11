package com.linkdrop.app.ui

import android.Manifest
import android.app.Activity
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.PackageManager
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.IBinder
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import com.linkdrop.app.net.LinkDropService

class MainActivity : ComponentActivity() {
    private var boundService by mutableStateOf<LinkDropService?>(null)
    private var sharedUri by mutableStateOf<Uri?>(null)
    private var isBound = false
    private var filePickRequested = false
    private var clipboardSendRequested = false
    private var pendingMirrorUuid: String? = null

    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName?, binder: IBinder?) {
            boundService = (binder as? LinkDropService.LocalBinder)?.service
            isBound = true
            sendClipboardIfReady()
        }

        override fun onServiceDisconnected(name: ComponentName?) {
            boundService = null
            isBound = false
        }
    }

    private val filePicker = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            runCatching {
                contentResolver.takePersistableUriPermission(
                    uri,
                    Intent.FLAG_GRANT_READ_URI_PERMISSION,
                )
            }
            sharedUri = uri
        }
    }

    private val permissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions(),
    ) { }

    private val mirrorPermissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestPermission(),
    ) {
        pendingMirrorUuid?.let(::launchMirrorProjection)
    }

    private val mirrorProjectionLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult(),
    ) { result ->
        val uuid = pendingMirrorUuid
        pendingMirrorUuid = null
        if (uuid == null) return@registerForActivityResult
        if (result.resultCode == Activity.RESULT_OK) {
            boundService?.startMirror(uuid, result.resultCode, result.data)
        } else {
            toast("Screen capture permission denied")
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        handleIntent(intent)
        setContent {
            LinkDropTheme {
                MainScreen(
                    service = boundService,
                    sharedUri = sharedUri,
                    onSharedHandled = { sharedUri = null },
                    onPickFile = { filePicker.launch(arrayOf("*/*")) },
                    onStartMirror = ::requestMirror,
                    onStopMirror = { boundService?.stopMirror() },
                    onRequestPermissions = ::requestRuntimePermissions,
                    onRestartService = ::restartService,
                )
            }
        }
        requestRuntimePermissions()
    }

    override fun onStart() {
        super.onStart()
        ensureService()
        if (!isBound) {
            bindService(
                Intent(this, LinkDropService::class.java),
                connection,
                Context.BIND_AUTO_CREATE,
            )
        }
    }

    override fun onResume() {
        super.onResume()
        sendClipboardIfReady()
        if (filePickRequested) {
            filePickRequested = false
            filePicker.launch(arrayOf("*/*"))
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) sendClipboardIfReady()
    }

    override fun onStop() {
        if (isBound) {
            unbindService(connection)
            isBound = false
            boundService = null
        }
        super.onStop()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        handleIntent(intent)
    }

    private fun ensureService() {
        ContextCompat.startForegroundService(
            this,
            Intent(this, LinkDropService::class.java),
        )
    }

    private fun restartService() {
        if (isBound) {
            unbindService(connection)
            isBound = false
        }
        boundService = null
        stopService(Intent(this, LinkDropService::class.java))
        android.os.Handler(android.os.Looper.getMainLooper()).postDelayed({
            if (isFinishing || isDestroyed) return@postDelayed
            ensureService()
            if (!isBound) {
                bindService(
                    Intent(this, LinkDropService::class.java),
                    connection,
                    Context.BIND_AUTO_CREATE,
                )
            }
        }, 500L)
    }

    private fun sendClipboardIfReady() {
        if (!clipboardSendRequested || !hasWindowFocus()) return
        val service = boundService ?: return
        clipboardSendRequested = false
        service.sendClipboardFromDevice()
    }

    private fun handleIntent(intent: Intent?) {
        if (intent != null && intent.action == LinkDropService.ACTION_SEND_CLIP) {
            intent.action = null
            clipboardSendRequested = true
            sendClipboardIfReady()
            return
        }
        if (intent != null && intent.action == LinkDropService.ACTION_SEND_FILES) {
            intent.action = null
            filePickRequested = true
            if (lifecycle.currentState.isAtLeast(Lifecycle.State.RESUMED)) {
                filePickRequested = false
                filePicker.launch(arrayOf("*/*"))
            }
            return
        }
        if (intent?.action != Intent.ACTION_SEND) return
        @Suppress("DEPRECATION")
        val uri = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            intent.getParcelableExtra(Intent.EXTRA_STREAM, Uri::class.java)
        } else {
            intent.getParcelableExtra(Intent.EXTRA_STREAM)
        }
        if (uri != null) {
            runCatching {
                contentResolver.takePersistableUriPermission(
                    uri,
                    Intent.FLAG_GRANT_READ_URI_PERMISSION,
                )
            }
            sharedUri = uri
        }
    }

    private fun requestMirror(uuid: String) {
        if (boundService?.isPeerConnected(uuid) != true) {
            toast("Connect the devices first")
            return
        }
        pendingMirrorUuid = uuid
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q &&
            ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) !=
            PackageManager.PERMISSION_GRANTED
        ) {
            mirrorPermissionLauncher.launch(Manifest.permission.RECORD_AUDIO)
        } else {
            launchMirrorProjection(uuid)
        }
    }

    private fun launchMirrorProjection(uuid: String) {
        pendingMirrorUuid = uuid
        val note = if (Build.VERSION.SDK_INT <= Build.VERSION_CODES.P) {
            "Tap Start now to share your screen. Android 9 and earlier share video only; secure screens may appear black."
        } else {
            "Tap Start now to share your screen. Secure screens may appear black."
        }
        android.widget.Toast.makeText(this, note, android.widget.Toast.LENGTH_LONG).show()
        val manager = getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        mirrorProjectionLauncher.launch(manager.createScreenCaptureIntent())
    }

    private fun toast(message: String) {
        android.widget.Toast.makeText(this, message, android.widget.Toast.LENGTH_SHORT).show()
    }

    private fun requestRuntimePermissions() {
        val wanted = buildList {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                add(Manifest.permission.POST_NOTIFICATIONS)
            }
            add(Manifest.permission.RECEIVE_SMS)
            add(Manifest.permission.SEND_SMS)
            if (Build.VERSION.SDK_INT <= Build.VERSION_CODES.P) {
                add(Manifest.permission.WRITE_EXTERNAL_STORAGE)
            }
        }
        val missing = wanted.filter {
            ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED
        }
        if (missing.isNotEmpty()) permissionLauncher.launch(missing.toTypedArray())
    }
}
