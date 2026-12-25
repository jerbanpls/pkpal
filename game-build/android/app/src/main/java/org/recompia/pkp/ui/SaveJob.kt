package org.recompia.pkp.ui

import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

/**
 * The one import, export or deletion of the saves that may run at a time. It belongs to the process, not to a page: leaving the page
 * neither ends it nor hides that it runs, and while it does nothing else may use the save folder (Play above all).
 */
object SaveJob {
    /** [result]: how the last one ended, true with its sentence or false with the reason; kept until [forget] or the next one. */
    data class State(val busy: Boolean = false, val result: Pair<Boolean, String>? = null)

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val _state = MutableStateFlow(State())
    val state: StateFlow<State> = _state.asStateFlow()
    val busy: Boolean get() = _state.value.busy

    /** Runs [work] (its value: the sentence to show, null for none), then [after]. False when one runs already. */
    fun start(after: () -> Unit, work: () -> String?): Boolean {
        val was = _state.value
        if (was.busy || !_state.compareAndSet(was, State(busy = true))) return false
        scope.launch {
            val end = runCatching(work)
            _state.value = State(result = end.fold({ said -> said?.let { true to it } }, { false to (it.message ?: it.javaClass.simpleName) }))
            after()
        }
        return true
    }

    fun forget() = _state.update { if (it.busy) it else State() }
}
