// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import android.content.Context
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Delete
import androidx.compose.material.icons.rounded.Edit
import androidx.compose.material.icons.rounded.Error
import androidx.compose.material.icons.rounded.Person
import androidx.compose.material.icons.rounded.PersonAdd
import androidx.compose.material.icons.rounded.SwapHoriz
import androidx.compose.material.icons.rounded.Warning
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.recompia.pkp.Paths
import org.recompia.pkp.Profiles
import org.recompia.pkp.R

/** Reads the current player list; falls back to the single built-in player when storage cannot be read. */
fun loadProfiles(): Profiles.Store = runCatching { Profiles.load(Paths.dataRoot) }.getOrElse {
    Profiles.Store(
        active = Profiles.DEFAULT_ID,
        profiles = listOf(Profiles.Profile(Profiles.DEFAULT_ID, Profiles.DEFAULT_NICKNAME, "", Profiles.DEFAULT_NICKNAME, "")),
    )
}

/** Home's entry card for player profiles. */
@Composable
fun ProfilesEntry(store: Profiles.Store, onOpen: () -> Unit) {
    val active = store.activeProfile()
    val detail = if (store.profiles.size <= 1) {
        stringResource(R.string.ui_profiles_home_one, active.name)
    } else {
        stringResource(R.string.ui_profiles_home_many, active.name, store.profiles.size)
    }
    GlassCard(Modifier.fillMaxWidth(), strong = false, padding = 6.dp) {
        NavRow(Icons.Rounded.Person, stringResource(R.string.ui_profiles), onOpen, detail = detail, background = Color.Transparent)
    }
}

private fun profileErrorText(ctx: Context, err: Throwable): String {
    if (err is Profiles.ProfileException) {
        return when (err.code) {
            Profiles.ErrorCode.EMPTY_NAME -> ctx.getString(R.string.ui_profiles_err_empty)
            Profiles.ErrorCode.NAME_TOO_LONG -> ctx.getString(R.string.ui_profiles_err_too_long, Profiles.MAX_NAME)
            Profiles.ErrorCode.CONTROL_CHARS -> ctx.getString(R.string.ui_profiles_err_control)
            Profiles.ErrorCode.DUPLICATE_NAME -> ctx.getString(R.string.ui_profiles_err_duplicate)
            else -> err.message ?: err.code.name
        }
    }
    return err.message ?: err.toString()
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun ProfilesScreen(onBack: () -> Unit) {
    val ctx = LocalContext.current
    val scope = rememberCoroutineScope()
    var store by remember { mutableStateOf(loadProfiles()) }
    var sizes by remember { mutableStateOf<Map<String, Long>>(emptyMap()) }
    var running by remember { mutableStateOf(GameSession.gameRunning(ctx)) }
    var busy by remember { mutableStateOf(false) }
    var error by remember { mutableStateOf<String?>(null) }

    var newName by remember { mutableStateOf("") }
    var addError by remember { mutableStateOf<String?>(null) }

    var renaming by remember { mutableStateOf<Profiles.Profile?>(null) }
    var renameText by remember { mutableStateOf("") }
    var renameError by remember { mutableStateOf<String?>(null) }

    var removing by remember { mutableStateOf<Profiles.Profile?>(null) }

    fun refreshSizes(s: Profiles.Store) {
        scope.launch {
            sizes = withContext(Dispatchers.IO) {
                s.profiles.associate { p -> p.id to runCatching { Profiles.saveSizeOf(Paths.dataRoot, p) }.getOrDefault(0L) }
            }
        }
    }

    LaunchedEffect(Unit) {
        running = GameSession.gameRunning(ctx)
        refreshSizes(store)
    }

    fun runAction(block: () -> Profiles.Store, onSuccess: (Profiles.Store) -> Unit = {}, onError: (Throwable) -> Unit = { error = profileErrorText(ctx, it) }) {
        if (busy) return
        running = GameSession.gameRunning(ctx)
        if (running) return
        busy = true
        error = null
        scope.launch {
            val res = withContext(Dispatchers.IO) { runCatching(block) }
            busy = false
            res.fold(
                onSuccess = { next ->
                    store = next
                    refreshSizes(next)
                    onSuccess(next)
                },
                onFailure = onError,
            )
        }
    }

    val editable = !running && !busy

    Page(stringResource(R.string.ui_profiles), onBack) {
        if (running) {
            Banner(stringResource(R.string.ui_profiles_running), Rc.warn, Rc.tintWarn, Icons.Rounded.Warning)
        }
        error?.let {
            Banner(it, Rc.danger, Rc.tintDanger, Icons.Rounded.Error)
        }
        Text(stringResource(R.string.ui_profiles_body), style = MaterialTheme.typography.bodyLarge, color = Rc.text2)

        store.profiles.forEach { p ->
            val isActive = p.id == store.active
            val bytes = sizes[p.id] ?: 0L
            GlassCard(Modifier.fillMaxWidth(), strong = isActive) {
                Row(
                    Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                        Text(p.name, style = MaterialTheme.typography.titleMedium, color = Rc.text)
                        Text(
                            if (bytes > 0L) stringResource(R.string.ui_profiles_save_size, ctx.size(bytes))
                            else stringResource(R.string.ui_profiles_no_save),
                            style = MaterialTheme.typography.bodySmall,
                            color = Rc.text3,
                        )
                    }
                    if (isActive) {
                        Pill(stringResource(R.string.ui_profiles_active), Rc.accent, Rc.tintAccent, Icons.Rounded.CheckCircle)
                    }
                }
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    if (!isActive) {
                        RcButton(
                            stringResource(R.string.ui_profiles_switch),
                            { runAction({ Profiles.select(ctx, p.id) }) },
                            icon = Icons.Rounded.SwapHoriz,
                            kind = Kind.PRIMARY,
                            enabled = editable,
                        )
                    }
                    RcButton(
                        stringResource(R.string.ui_profiles_rename),
                        {
                            renaming = p
                            renameText = p.name
                            renameError = null
                        },
                        icon = Icons.Rounded.Edit,
                        kind = Kind.QUIET,
                        enabled = editable,
                    )
                    if (p.id != Profiles.DEFAULT_ID) {
                        RcButton(
                            stringResource(R.string.ui_profiles_remove),
                            { removing = p },
                            icon = Icons.Rounded.Delete,
                            kind = Kind.DANGER,
                            enabled = editable,
                        )
                    }
                }
            }
        }

        GlassCard(Modifier.fillMaxWidth(), strong = false) {
            SectionTitle(stringResource(R.string.ui_profiles_add))
            OutlinedTextField(
                value = newName,
                onValueChange = { newName = it; addError = null },
                label = { Text(stringResource(R.string.ui_profiles_name_label)) },
                singleLine = true,
                enabled = editable,
                modifier = Modifier.fillMaxWidth(),
            )
            addError?.let {
                Text(it, style = MaterialTheme.typography.bodySmall, color = Rc.danger)
            }
            RcButton(
                stringResource(R.string.ui_profiles_create),
                {
                    val candidate = newName
                    runAction(
                        block = { Profiles.add(ctx, candidate).first },
                        onSuccess = { newName = ""; addError = null },
                        onError = { addError = profileErrorText(ctx, it) },
                    )
                },
                icon = Icons.Rounded.PersonAdd,
                kind = Kind.PRIMARY,
                enabled = editable && newName.isNotBlank(),
            )
        }
    }

    renaming?.let { target ->
        AlertDialog(
            onDismissRequest = { renaming = null; renameError = null },
            containerColor = Rc.solidRaised,
            title = { Text(stringResource(R.string.ui_profiles_rename_title), style = MaterialTheme.typography.headlineSmall) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedTextField(
                        value = renameText,
                        onValueChange = { renameText = it; renameError = null },
                        label = { Text(stringResource(R.string.ui_profiles_name_label)) },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    renameError?.let {
                        Text(it, style = MaterialTheme.typography.bodySmall, color = Rc.danger)
                    }
                }
            },
            confirmButton = {
                RcButton(
                    stringResource(R.string.ui_profiles_save),
                    {
                        val candidate = renameText
                        runAction(
                            block = { Profiles.rename(ctx, target.id, candidate) },
                            onSuccess = { renaming = null; renameError = null },
                            onError = { renameError = profileErrorText(ctx, it) },
                        )
                    },
                    kind = Kind.PRIMARY,
                    enabled = editable && renameText.isNotBlank(),
                )
            },
            dismissButton = {
                RcButton(
                    stringResource(R.string.ui_cancel),
                    { renaming = null; renameError = null },
                    Modifier.initialFocus(),
                    kind = Kind.QUIET,
                )
            },
        )
    }

    removing?.let { target ->
        Confirm(
            title = stringResource(R.string.ui_profiles_remove_title, target.name),
            text = stringResource(R.string.ui_profiles_remove_body, target.name),
            yes = stringResource(R.string.ui_profiles_remove),
            onYes = {
                val id = target.id
                removing = null
                runAction({ Profiles.remove(ctx, id) })
            },
            onDismiss = { removing = null },
        )
    }
}
