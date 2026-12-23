// SPDX-License-Identifier: GPL-3.0-or-later
package org.recompia.pkp.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import org.recompia.pkp.OldFolder
import org.recompia.pkp.Paths
import org.recompia.pkp.R

/** Where the question about an old Recompia folder stands; null in [UiState] when there is none to ask. */
data class OldFolderState(val busy: Boolean = false, val error: String? = null)

/** Asked once, before anything else, when a Recompia folder is on the phone and PKPal's is not ([OldFolder]). */
@Composable
fun OldFolderPage(vm: AppViewModel, state: OldFolderState) {
    val old = shown(Paths.oldDataRoot.path)
    val new = shown(Paths.dataRoot.path)
    ArtBackground(sharp = false) {
        Column(
            Modifier.fillMaxSize().windowInsetsPadding(WindowInsets.safeDrawing).verticalScroll(rememberScrollState()).padding(16.dp),
            horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.Center,
        ) {
            GlassCard(Modifier.widthIn(max = 640.dp).fillMaxWidth()) {
                Heading(stringResource(R.string.ui_old_title))
                Body(stringResource(R.string.ui_old_body, old))
                Choice(R.string.ui_old_copy, stringResource(R.string.ui_old_copy_note, old), Kind.PRIMARY, state, first = true) { vm.answerOldFolder(OldFolder::copySave) }
                Choice(R.string.ui_old_move, stringResource(R.string.ui_old_move_note, old, new), Kind.SECONDARY, state) { vm.answerOldFolder(OldFolder::move) }
                Choice(R.string.ui_old_fresh, stringResource(R.string.ui_old_fresh_note, old), Kind.QUIET, state) { vm.answerOldFolder { _, n -> OldFolder.startFresh(n) } }
                if (state.busy) Body(stringResource(R.string.ui_old_busy))
                state.error?.let { Body(stringResource(R.string.ui_old_failed, it), Rc.warn) }
            }
        }
    }
}

@Composable
private fun Choice(label: Int, note: String, kind: Kind, state: OldFolderState, first: Boolean = false, onClick: () -> Unit) {
    RcButton(stringResource(label), onClick, Modifier.fillMaxWidth().let { if (first) it.initialFocus() else it }, kind = kind, big = first, enabled = !state.busy)
    Text(note, style = MaterialTheme.typography.bodySmall, color = Rc.text3)
}
