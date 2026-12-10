package com.linkdrop.app.ui

import android.Manifest
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Build
import android.os.Bundle
import android.os.IBinder
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ArrowBack
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.foundation.layout.padding
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import com.linkdrop.app.net.LinkDropService

class SettingsActivity : ComponentActivity() {
    private var boundService by mutableStateOf<LinkDropService?>(null)
    private var isBound = false

    private val connection = object : ServiceConnection {
        override fun onServiceConnected(name: ComponentName?, binder: IBinder?) {
            boundService = (binder as? LinkDropService.LocalBinder)?.service
            isBound = true
        }

        override fun onServiceDisconnected(name: ComponentName?) {
            boundService = null
            isBound = false
        }
    }

    @OptIn(ExperimentalMaterial3Api::class)
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            LinkDropTheme {
                Scaffold(
                    topBar = {
                        TopAppBar(
                            title = { Text("Settings") },
                            navigationIcon = {
                                IconButton(onClick = { finish() }) {
                                    Icon(Icons.Default.ArrowBack, contentDescription = "Back")
                                }
                            },
                        )
                    },
                ) { padding ->
                    androidx.compose.foundation.layout.Box(
                        Modifier.padding(padding),
                    ) {
                        SettingsScreen(
                            service = boundService,
                            onRequestPermissions = ::requestPermissions,
                            onRestartService = ::restartService,
                        )
                    }
                }
            }
        }
    }

    override fun onStart() {
        super.onStart()
        ContextCompat.startForegroundService(
            this,
            Intent(this, LinkDropService::class.java),
        )
        if (!isBound) {
            bindService(
                Intent(this, LinkDropService::class.java),
                connection,
                Context.BIND_AUTO_CREATE,
            )
        }
    }

    override fun onStop() {
        if (isBound) {
            unbindService(connection)
            isBound = false
            boundService = null
        }
        super.onStop()
    }

    private fun requestPermissions() {
        val wanted = buildList {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                add(Manifest.permission.POST_NOTIFICATIONS)
            }
            add(Manifest.permission.RECEIVE_SMS)
            add(Manifest.permission.SEND_SMS)
        }.filter {
            ContextCompat.checkSelfPermission(this, it) !=
                android.content.pm.PackageManager.PERMISSION_GRANTED
        }
        if (wanted.isNotEmpty()) {
            ActivityCompat.requestPermissions(this, wanted.toTypedArray(), 42)
        }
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
            ContextCompat.startForegroundService(
                this,
                Intent(this, LinkDropService::class.java),
            )
            if (!isBound) {
                bindService(
                    Intent(this, LinkDropService::class.java),
                    connection,
                    Context.BIND_AUTO_CREATE,
                )
            }
        }, 500L)
    }
}
