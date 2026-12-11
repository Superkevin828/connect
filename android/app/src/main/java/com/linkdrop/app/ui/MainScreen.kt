package com.linkdrop.app.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.widget.Toast
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.ContentCopy
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.Devices
import androidx.compose.material.icons.filled.Error
import androidx.compose.material.icons.filled.Folder
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.Message
import androidx.compose.material.icons.filled.Phone
import androidx.compose.material.icons.filled.Send
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.Sync
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.AssistChip
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.core.content.FileProvider
import com.linkdrop.app.identity.PeerRecord
import com.linkdrop.app.net.LinkDropService
import com.linkdrop.app.util.AppState
import com.linkdrop.app.util.DiscoveredDevice
import com.linkdrop.app.util.MessageItem
import com.linkdrop.app.util.MirrorStatus
import com.linkdrop.app.util.SessionStatus
import com.linkdrop.app.util.TransferItem
import java.io.File
import java.text.DateFormat
import java.util.Date

private enum class Tab(val label: String) {
    Devices("Devices"),
    Messages("Messages"),
    Files("Files"),
    Settings("Settings"),
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun MainScreen(
    service: LinkDropService?,
    sharedUri: Uri?,
    onSharedHandled: () -> Unit,
    onPickFile: () -> Unit,
    onStartMirror: (String) -> Unit,
    onStopMirror: () -> Unit,
    onRequestPermissions: () -> Unit,
    onRestartService: () -> Unit,
) {
    val context = LocalContext.current
    val running by AppState.running.collectAsState()
    val status by AppState.status.collectAsState()
    val peers by AppState.peers.collectAsState()
    val discovered by AppState.discovered.collectAsState()
    val sessions by AppState.sessions.collectAsState()
    val pairing by AppState.pairing.collectAsState()
    val messages by AppState.messages.collectAsState()
    val transfers by AppState.transfers.collectAsState()
    val mirror by AppState.mirror.collectAsState()
    var tab by rememberSaveable { mutableIntStateOf(0) }
    var replyTarget by remember { mutableStateOf<MessageItem?>(null) }

    Scaffold(
        topBar = {
            TopAppBar(
                title = {
                    Column {
                        Text("LinkDrop")
                        Text(
                            status,
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                },
                actions = {
                    TextButton(
                        onClick = {
                            val active = service
                            if (active != null) {
                                active.sendClipboardFromDevice()
                            } else {
                                Toast.makeText(
                                    context,
                                    "LinkDrop is starting",
                                    Toast.LENGTH_SHORT,
                                ).show()
                            }
                        },
                    ) {
                        Icon(Icons.Default.ContentCopy, contentDescription = null)
                        Spacer(Modifier.width(4.dp))
                        Text("Send clip")
                    }
                    IconButton(
                        onClick = {
                            context.startActivity(Intent(context, SettingsActivity::class.java))
                        },
                    ) {
                        Icon(Icons.Default.Settings, contentDescription = "Settings")
                    }
                },
            )
        },
        bottomBar = {
            NavigationBar {
                Tab.entries.forEachIndexed { index, item ->
                    val icon = when (item) {
                        Tab.Devices -> Icons.Default.Devices
                        Tab.Messages -> Icons.Default.Message
                        Tab.Files -> Icons.Default.Folder
                        Tab.Settings -> Icons.Default.Settings
                    }
                    NavigationBarItem(
                        selected = tab == index,
                        onClick = { tab = index },
                        icon = { Icon(icon, contentDescription = item.label) },
                        label = { Text(item.label) },
                    )
                }
            }
        },
        floatingActionButton = {
            if (tab == Tab.Files.ordinal) {
                ExtendedFloatingActionButton(
                    onClick = onPickFile,
                    icon = { Icon(Icons.Default.Send, contentDescription = null) },
                    text = { Text("Send file") },
                )
            }
        },
    ) { innerPadding ->
        Box(Modifier.fillMaxSize().padding(innerPadding)) {
            when (Tab.entries[tab]) {
                Tab.Devices -> DevicesScreen(
                    peers = peers,
                    discovered = discovered,
                    sessions = sessions,
                    service = service,
                    running = running,
                    status = status,
                    mirror = mirror,
                    onStartMirror = onStartMirror,
                    onStopMirror = onStopMirror,
                )
                Tab.Messages -> MessagesScreen(
                    messages = messages,
                    onReply = { replyTarget = it },
                    onDismiss = { message ->
                        service?.dismissMessage(message.peerUuid, message.id, message.kind)
                        if (message.kind == "clipboard") AppState.removeMessage(message.id)
                    },
                )
                Tab.Files -> FilesScreen(
                    transfers = transfers,
                    onCancel = { service?.cancelTransfer(it) },
                )
                Tab.Settings -> SettingsScreen(
                    service = service,
                    onRequestPermissions = onRequestPermissions,
                    onRestartService = onRestartService,
                )
            }
        }
    }

    val pairPrompt = pairing
    if (pairPrompt != null) {
        AlertDialog(
            onDismissRequest = { service?.confirmPair(pairPrompt.uuid, false) },
            title = { Text("Pair with ${pairPrompt.name}") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    Text("Check that both devices show the same six-digit code.")
                    Text(
                        pairPrompt.code,
                        style = MaterialTheme.typography.displaySmall,
                        fontFamily = FontFamily.Monospace,
                        fontWeight = FontWeight.Bold,
                    )
                    Text(
                        when {
                            pairPrompt.localConfirmed && pairPrompt.remoteConfirmed -> "Paired"
                            pairPrompt.localConfirmed -> "Waiting for the other device…"
                            pairPrompt.remoteConfirmed -> "The other device accepted"
                            else -> "Confirm only if the codes match."
                        },
                        style = MaterialTheme.typography.bodySmall,
                    )
                }
            },
            confirmButton = {
                TextButton(
                    onClick = { service?.confirmPair(pairPrompt.uuid, true) },
                    enabled = !pairPrompt.localConfirmed,
                ) {
                    Text(if (pairPrompt.localConfirmed) "Confirmed" else "Codes match")
                }
            },
            dismissButton = {
                TextButton(onClick = { service?.confirmPair(pairPrompt.uuid, false) }) {
                    Text("Reject")
                }
            },
        )
    }

    val uriToShare = sharedUri
    if (uriToShare != null) {
        AlertDialog(
            onDismissRequest = onSharedHandled,
            title = { Text("Send to") },
            text = {
                if (peers.isEmpty()) {
                    Text("Pair a device first.")
                } else {
                    LazyColumn(
                        modifier = Modifier.heightIn(max = 320.dp),
                        verticalArrangement = Arrangement.spacedBy(4.dp),
                    ) {
                        items(peers, key = { it.uuid }) { peer ->
                            Surface(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clickable {
                                        service?.sendFile(peer.uuid, uriToShare)
                                        onSharedHandled()
                                    },
                                shape = RoundedCornerShape(10.dp),
                                color = MaterialTheme.colorScheme.surfaceVariant,
                            ) {
                                Row(
                                    Modifier.padding(14.dp),
                                    verticalAlignment = Alignment.CenterVertically,
                                ) {
                                    Icon(Icons.Default.Send, contentDescription = null)
                                    Spacer(Modifier.width(12.dp))
                                    Text(peer.name)
                                }
                            }
                        }
                    }
                }
            },
            confirmButton = {
                TextButton(onClick = onSharedHandled) { Text("Cancel") }
            },
        )
    }

    val target = replyTarget
    if (target != null) {
        var reply by remember(target.id) { mutableStateOf("") }
        AlertDialog(
            onDismissRequest = { replyTarget = null },
            title = { Text("Reply to ${target.source}") },
            text = {
                OutlinedTextField(
                    value = reply,
                    onValueChange = { reply = it },
                    label = { Text("Message") },
                    minLines = 2,
                    modifier = Modifier.fillMaxWidth(),
                )
            },
            confirmButton = {
                TextButton(
                    onClick = {
                        service?.replyTo(target.peerUuid, target.id, target.kind, reply)
                        replyTarget = null
                    },
                    enabled = reply.isNotBlank(),
                ) { Text("Send") }
            },
            dismissButton = {
                TextButton(onClick = { replyTarget = null }) { Text("Cancel") }
            },
        )
    }
}

@Composable
private fun DevicesScreen(
    peers: List<PeerRecord>,
    discovered: List<DiscoveredDevice>,
    sessions: List<SessionStatus>,
    service: LinkDropService?,
    running: Boolean,
    status: String,
    mirror: MirrorStatus?,
    onStartMirror: (String) -> Unit,
    onStopMirror: () -> Unit,
) {
    val sessionsByUuid = sessions.associateBy { it.uuid }
    val unpaired = discovered.filter { device -> peers.none { it.uuid == device.uuid } }
    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = androidx.compose.foundation.layout.PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        item {
            Card(
                colors = CardDefaults.cardColors(
                    containerColor = if (running) {
                        MaterialTheme.colorScheme.primaryContainer
                    } else {
                        MaterialTheme.colorScheme.errorContainer
                    },
                ),
            ) {
                Row(
                    Modifier.fillMaxWidth().padding(16.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Icon(
                        if (running) Icons.Default.Sync else Icons.Default.Error,
                        contentDescription = null,
                    )
                    Spacer(Modifier.width(12.dp))
                    Column(Modifier.weight(1f)) {
                        Text(
                            if (running) "LinkDrop is running" else "LinkDrop is stopped",
                            fontWeight = FontWeight.SemiBold,
                        )
                        Text(status, style = MaterialTheme.typography.bodySmall)
                    }
                    Column(horizontalAlignment = Alignment.End) {
                        Text("${peers.size} paired", style = MaterialTheme.typography.labelSmall)
                        Text(
                            "${sessions.count { it.trusted }} online",
                            style = MaterialTheme.typography.labelSmall,
                        )
                    }
                }
            }
        }

        if (peers.isEmpty() && unpaired.isEmpty()) {
            item {
                EmptyState(
                    title = "No devices yet",
                    text = "Run LinkDrop on your PC, keep both devices on the same Wi-Fi, then pair.",
                )
            }
        }

        if (peers.isNotEmpty()) {
            item {
                Text(
                    "Paired devices",
                    style = MaterialTheme.typography.titleSmall,
                    modifier = Modifier.padding(top = 8.dp),
                )
            }
            items(peers, key = { "peer-${it.uuid}" }) { peer ->
                PairedPeerCard(
                    peer = peer,
                    session = sessionsByUuid[peer.uuid],
                    service = service,
                    mirror = mirror,
                    onStartMirror = onStartMirror,
                    onStopMirror = onStopMirror,
                )
            }
        }

        if (unpaired.isNotEmpty()) {
            item {
                Text(
                    "Nearby",
                    style = MaterialTheme.typography.titleSmall,
                    modifier = Modifier.padding(top = 8.dp),
                )
            }
            items(unpaired, key = { "nearby-${it.uuid}" }) { device ->
                Card {
                    Column(Modifier.fillMaxWidth().padding(14.dp)) {
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Column(Modifier.weight(1f)) {
                                Text(device.name, fontWeight = FontWeight.SemiBold)
                                Text(
                                    device.addresses.firstOrNull().orEmpty() +
                                        " · " + device.source,
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                                )
                            }
                            Button(onClick = { service?.pairWith(device.uuid) }) {
                                Text("Pair")
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun PairedPeerCard(
    peer: PeerRecord,
    session: SessionStatus?,
    service: LinkDropService?,
    mirror: MirrorStatus?,
    onStartMirror: (String) -> Unit,
    onStopMirror: () -> Unit,
) {
    Card {
        Column(Modifier.fillMaxWidth().padding(14.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(peer.name, fontWeight = FontWeight.SemiBold)
                    Text(
                        peer.endpoints.firstOrNull() ?: peer.uuid.take(8),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                AssistChip(
                    onClick = { },
                    label = {
                        Text(
                            when {
                                session?.trusted == true -> session.transport
                                session != null -> "pairing"
                                else -> "offline"
                            },
                        )
                    },
                )
            }
            Spacer(Modifier.height(8.dp))
            Row(
                modifier = Modifier.horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                PermissionChip("Notif", peer.permissions.notifications) { value ->
                    service?.setPermission(peer.uuid, "notifications", value)
                }
                PermissionChip("SMS", peer.permissions.sms) { value ->
                    service?.setPermission(peer.uuid, "sms", value)
                }
                PermissionChip("Clip", peer.permissions.clipboard) { value ->
                    service?.setPermission(peer.uuid, "clipboard", value)
                }
                PermissionChip("Files", peer.permissions.files) { value ->
                    service?.setPermission(peer.uuid, "files", value)
                }
                PermissionChip("Ring", peer.permissions.ring) { value ->
                    service?.setPermission(peer.uuid, "ring", value)
                }
                PermissionChip("Lock", peer.permissions.lock) { value ->
                    service?.setPermission(peer.uuid, "lock", value)
                }
            }
            HorizontalDivider(Modifier.padding(vertical = 8.dp))
            Row(
                modifier = Modifier.horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                if (session == null || !session.trusted) {
                    TextButton(onClick = { service?.connectTo(peer.uuid, false, null) }) {
                        Icon(Icons.Default.Sync, contentDescription = null)
                        Spacer(Modifier.width(4.dp))
                        Text("Connect")
                    }
                }
                val mirroring = mirror?.uuid == peer.uuid
                TextButton(
                    onClick = {
                        if (mirroring) onStopMirror() else onStartMirror(peer.uuid)
                    },
                    enabled = mirroring || mirror == null,
                ) {
                    Text(if (mirroring) "STOP MIRROR" else "Mirror phone screen")
                }
                TextButton(onClick = { service?.ringPeer(peer.uuid) }) {
                    Icon(Icons.Default.Phone, contentDescription = null)
                    Spacer(Modifier.width(4.dp))
                    Text("Ring")
                }
                TextButton(onClick = { service?.lockPeer(peer.uuid) }) {
                    Icon(Icons.Default.Lock, contentDescription = null)
                    Spacer(Modifier.width(4.dp))
                    Text("Lock")
                }
                TextButton(onClick = { service?.forgetPeer(peer.uuid) }) {
                    Icon(Icons.Default.Delete, contentDescription = null)
                    Spacer(Modifier.width(4.dp))
                    Text("Forget")
                }
            }
        }
    }
}

@Composable
private fun PermissionChip(label: String, selected: Boolean, onToggle: (Boolean) -> Unit) {
    FilterChip(
        selected = selected,
        onClick = { onToggle(!selected) },
        label = { Text(label) },
    )
}

@Composable
private fun MessagesScreen(
    messages: List<MessageItem>,
    onReply: (MessageItem) -> Unit,
    onDismiss: (MessageItem) -> Unit,
) {
    if (messages.isEmpty()) {
        EmptyState(
            title = "No messages",
            text = "Notifications, SMS, and clipboard items from your PC show up here.",
        )
        return
    }
    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = androidx.compose.foundation.layout.PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        items(messages, key = { it.id }) { message ->
            MessageCard(message, onReply, onDismiss)
        }
    }
}

@Composable
private fun MessageCard(
    message: MessageItem,
    onReply: (MessageItem) -> Unit,
    onDismiss: (MessageItem) -> Unit,
) {
    val context = LocalContext.current
    Card {
        Column(Modifier.fillMaxWidth().padding(14.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(
                        message.source,
                        style = MaterialTheme.typography.labelMedium,
                        color = MaterialTheme.colorScheme.primary,
                    )
                    if (message.title.isNotBlank()) {
                        Text(message.title, fontWeight = FontWeight.SemiBold)
                    }
                }
                Text(
                    DateFormat.getDateTimeInstance(DateFormat.SHORT, DateFormat.SHORT)
                        .format(Date(message.receivedAt)),
                    style = MaterialTheme.typography.labelSmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
            if (message.text.isNotBlank()) {
                Spacer(Modifier.height(4.dp))
                Text(message.text, maxLines = 8, overflow = TextOverflow.Ellipsis)
            }
            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                if (message.kind == "clipboard") {
                    TextButton(
                        onClick = {
                            val clipboard = context.getSystemService(Context.CLIPBOARD_SERVICE)
                                as ClipboardManager
                            clipboard.setPrimaryClip(ClipData.newPlainText("LinkDrop", message.text))
                            Toast.makeText(context, "Copied", Toast.LENGTH_SHORT).show()
                        },
                    ) {
                        Icon(Icons.Default.ContentCopy, contentDescription = null)
                        Spacer(Modifier.width(4.dp))
                        Text("Copy")
                    }
                }
                if (message.replyable) {
                    TextButton(onClick = { onReply(message) }) {
                        Icon(Icons.Default.Send, contentDescription = null)
                        Spacer(Modifier.width(4.dp))
                        Text("Reply")
                    }
                }
                TextButton(onClick = { onDismiss(message) }) {
                    Text("Dismiss")
                }
            }
        }
    }
}

@Composable
private fun FilesScreen(
    transfers: List<TransferItem>,
    onCancel: (String) -> Unit,
) {
    if (transfers.isEmpty()) {
        EmptyState(
            title = "No transfers",
            text = "Send a file from the PC or use the send button to share a file here.",
        )
        return
    }
    val context = LocalContext.current
    LazyColumn(
        modifier = Modifier.fillMaxSize(),
        contentPadding = androidx.compose.foundation.layout.PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        items(transfers, key = { it.id }) { transfer ->
            Card {
                Column(Modifier.fillMaxWidth().padding(14.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Icon(
                            if (transfer.state == "complete") Icons.Default.CheckCircle
                            else if (transfer.state == "failed") Icons.Default.Error
                            else Icons.Default.Folder,
                            contentDescription = null,
                            tint = when (transfer.state) {
                                "complete" -> MaterialTheme.colorScheme.primary
                                "failed" -> MaterialTheme.colorScheme.error
                                else -> MaterialTheme.colorScheme.onSurfaceVariant
                            },
                        )
                        Spacer(Modifier.width(10.dp))
                        Column(Modifier.weight(1f)) {
                            Text(
                                transfer.name,
                                fontWeight = FontWeight.SemiBold,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                            Text(
                                "${transfer.direction} · ${formatBytes(transfer.bytes)} / " +
                                    formatBytes(transfer.size),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                        Text(
                            transfer.state,
                            style = MaterialTheme.typography.labelSmall,
                            color = if (transfer.state == "failed") {
                                MaterialTheme.colorScheme.error
                            } else {
                                MaterialTheme.colorScheme.onSurfaceVariant
                            },
                        )
                    }
                    if (transfer.state !in listOf("complete", "failed")) {
                        Spacer(Modifier.height(8.dp))
                        val fraction = if (transfer.size > 0) {
                            (transfer.bytes.toFloat() / transfer.size).coerceIn(0f, 1f)
                        } else {
                            0f
                        }
                        LinearProgressIndicator(
                            progress = { fraction },
                            modifier = Modifier.fillMaxWidth(),
                        )
                    }
                    transfer.error?.let {
                        Text(
                            it,
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.error,
                        )
                    }
                    Row {
                        if (transfer.state !in listOf("complete", "failed")) {
                            TextButton(onClick = { onCancel(transfer.id) }) {
                                Text("Cancel")
                            }
                        }
                        if (transfer.state == "complete" && transfer.path != null) {
                            TextButton(onClick = { openFile(context, transfer.path) }) {
                                Text("Open")
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun EmptyState(title: String, text: String) {
    Box(Modifier.fillMaxSize().padding(32.dp), contentAlignment = Alignment.Center) {
        Column(horizontalAlignment = Alignment.CenterHorizontally) {
            Icon(
                Icons.Default.Devices,
                contentDescription = null,
                modifier = Modifier.size(54.dp),
                tint = MaterialTheme.colorScheme.primary,
            )
            Spacer(Modifier.height(12.dp))
            Text(title, style = MaterialTheme.typography.titleMedium)
            Spacer(Modifier.height(4.dp))
            Text(
                text,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                textAlign = androidx.compose.ui.text.style.TextAlign.Center,
            )
        }
    }
}

private fun openFile(context: Context, path: String) {
    try {
        val uri = if (path.startsWith("content:")) {
            Uri.parse(path)
        } else {
            val file = if (path.startsWith("file:")) {
                Uri.parse(path).path?.let(::File) ?: File(path)
            } else {
                File(path)
            }
            FileProvider.getUriForFile(context, "${context.packageName}.files", file)
        }
        val mime = context.contentResolver.getType(uri) ?: "*/*"
        context.startActivity(
            Intent(Intent.ACTION_VIEW)
                .setDataAndType(uri, mime)
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION),
        )
    } catch (exception: Exception) {
        Toast.makeText(context, "Cannot open file: ${exception.message}", Toast.LENGTH_SHORT).show()
    }
}

private fun formatBytes(bytes: Long): String {
    if (bytes < 1024) return "$bytes B"
    val units = listOf("KB", "MB", "GB", "TB")
    var value = bytes.toDouble()
    var unit = -1
    while (value >= 1024 && unit < units.lastIndex) {
        value /= 1024
        unit++
    }
    return "%.1f %s".format(value, units[unit])
}
