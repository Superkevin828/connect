package com.linkdrop.app.ui

import android.app.admin.DevicePolicyManager
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.provider.Settings
import android.widget.Toast
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import com.linkdrop.app.features.DeviceAdminReceiver
import com.linkdrop.app.identity.SettingsStore
import com.linkdrop.app.net.LinkDropService

@Composable
fun SettingsScreen(
    service: LinkDropService?,
    onRequestPermissions: () -> Unit,
    onRestartService: () -> Unit,
) {
    val context = LocalContext.current
    val store = remember(context) { SettingsStore(context) }
    var deviceName by rememberSaveable { mutableStateOf(store.deviceName) }
    var downloadsFolder by rememberSaveable { mutableStateOf(store.downloadsFolder) }
    var enableUdp by rememberSaveable { mutableStateOf(store.enableUdp) }
    var enableMdns by rememberSaveable { mutableStateOf(store.enableMdns) }
    var clipboardSync by rememberSaveable { mutableStateOf(store.clipboardSync) }
    var dontSyncPasswords by rememberSaveable { mutableStateOf(store.dontSyncPasswords) }
    var startOnBoot by rememberSaveable { mutableStateOf(store.startOnBoot) }
    var autoConfirm by rememberSaveable { mutableStateOf(store.autoConfirmPairing) }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        Card {
            Column(Modifier.fillMaxWidth().padding(16.dp)) {
                Text("Device", style = MaterialTheme.typography.titleMedium)
                Spacer(Modifier.height(8.dp))
                OutlinedTextField(
                    value = deviceName,
                    onValueChange = { deviceName = it },
                    label = { Text("Device name") },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                Spacer(Modifier.height(8.dp))
                OutlinedTextField(
                    value = downloadsFolder,
                    onValueChange = { downloadsFolder = it },
                    label = { Text("Downloads folder") },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                Spacer(Modifier.height(12.dp))
                Button(
                    onClick = {
                        store.deviceName = deviceName.trim()
                        store.downloadsFolder = downloadsFolder.trim().ifBlank { "Download/LinkDrop" }
                        store.enableUdp = enableUdp
                        store.enableMdns = enableMdns
                        store.clipboardSync = clipboardSync
                        store.dontSyncPasswords = dontSyncPasswords
                        store.startOnBoot = startOnBoot
                        store.autoConfirmPairing = autoConfirm
                        if (deviceName.isNotBlank()) service?.renameDevice(deviceName)
                        Toast.makeText(
                            context,
                            "Saved. Restart LinkDrop to apply discovery changes.",
                            Toast.LENGTH_SHORT,
                        ).show()
                    },
                ) {
                    Text("Save settings")
                }
            }
        }

        Card {
            Column(Modifier.fillMaxWidth().padding(16.dp)) {
                Text("Discovery", style = MaterialTheme.typography.titleMedium)
                SwitchRow("UDP discovery", "Broadcast on the local network", enableUdp) {
                    enableUdp = it
                }
                SwitchRow("mDNS discovery", "Advertise with Bonjour/NSD", enableMdns) {
                    enableMdns = it
                }
            }
        }

        Card {
            Column(Modifier.fillMaxWidth().padding(16.dp)) {
                Text("Sharing", style = MaterialTheme.typography.titleMedium)
                SwitchRow(
                    "Receive clipboard",
                    "Apply clipboard items from your PC; use Send clip to push copied text",
                    clipboardSync,
                ) {
                    clipboardSync = it
                }
                SwitchRow(
                    "Skip passwords",
                    "Do not send or apply sensitive clipboard items",
                    dontSyncPasswords,
                ) {
                    dontSyncPasswords = it
                }
                SwitchRow("Start on boot", "Run LinkDrop after the phone restarts", startOnBoot) {
                    startOnBoot = it
                }
                SwitchRow(
                    "Auto-confirm pairing",
                    "Only use on devices you fully trust",
                    autoConfirm,
                ) { autoConfirm = it }
            }
        }

        Card {
            Column(Modifier.fillMaxWidth().padding(16.dp)) {
                Text("Permissions", style = MaterialTheme.typography.titleMedium)
                Spacer(Modifier.height(4.dp))
                Text(
                    "Notification access mirrors notifications. Device admin enables remote lock. " +
                        "SMS permissions enable message mirroring.",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(8.dp))
                OutlinedButton(
                    onClick = {
                        context.startActivity(
                            Intent(Settings.ACTION_NOTIFICATION_LISTENER_SETTINGS),
                        )
                    },
                    modifier = Modifier.fillMaxWidth(),
                ) { Text("Notification access") }
                Spacer(Modifier.height(6.dp))
                OutlinedButton(
                    onClick = { openDeviceAdmin(context) },
                    modifier = Modifier.fillMaxWidth(),
                ) { Text("Device administrator (remote lock)") }
                Spacer(Modifier.height(6.dp))
                OutlinedButton(
                    onClick = onRequestPermissions,
                    modifier = Modifier.fillMaxWidth(),
                ) { Text("Request SMS and notification permissions") }
            }
        }

        Card {
            Column(Modifier.fillMaxWidth().padding(16.dp)) {
                Text("Service", style = MaterialTheme.typography.titleMedium)
                Spacer(Modifier.height(4.dp))
                Text(
                    "Restart after changing discovery, name, or permissions.",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(8.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Button(onClick = onRestartService) { Text("Restart LinkDrop") }
                    TextButton(onClick = { service?.reconnectAll() }) {
                        Text("Reconnect peers")
                    }
                }
            }
        }

        Spacer(Modifier.height(24.dp))
    }
}

@Composable
private fun SwitchRow(
    title: String,
    subtitle: String,
    checked: Boolean,
    onChange: (Boolean) -> Unit,
) {
    Row(
        modifier = Modifier.fillMaxWidth().padding(vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text(title)
            Text(
                subtitle,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
        Switch(checked = checked, onCheckedChange = onChange)
    }
}

private fun openDeviceAdmin(context: Context) {
    val manager = context.getSystemService(Context.DEVICE_POLICY_SERVICE) as DevicePolicyManager
    val component = ComponentName(context, DeviceAdminReceiver::class.java)
    if (manager.isAdminActive(component)) {
        Toast.makeText(context, "Remote lock is already enabled", Toast.LENGTH_SHORT).show()
        return
    }
    context.startActivity(
        Intent(DevicePolicyManager.ACTION_ADD_DEVICE_ADMIN)
            .putExtra(DevicePolicyManager.EXTRA_DEVICE_ADMIN, component)
            .putExtra(
                DevicePolicyManager.EXTRA_ADD_EXPLANATION,
                "Allow a paired device to lock this phone when it is lost.",
            ),
    )
}
