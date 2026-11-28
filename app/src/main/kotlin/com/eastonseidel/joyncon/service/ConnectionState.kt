package com.eastonseidel.joyncon.service

import android.content.Context
import android.hardware.input.InputManager
import android.view.InputDevice
import com.eastonseidel.joyncon.joycon.JoyConIds
import com.eastonseidel.joyncon.model.JoyConRole
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow

data class NativeConnectionState(val leftSeen: Boolean = false, val rightSeen: Boolean = false)

object ConnectionState {
    private val _state = MutableStateFlow(NativeConnectionState())
    val state: StateFlow<NativeConnectionState> = _state

    private lateinit var inputManager: InputManager

    private val deviceListener = object : InputManager.InputDeviceListener {
        override fun onInputDeviceAdded(deviceId: Int) = rescan()
        override fun onInputDeviceRemoved(deviceId: Int) = rescan()
        override fun onInputDeviceChanged(deviceId: Int) = rescan()
    }

    fun init(context: Context) {
        if (::inputManager.isInitialized) return
        inputManager = context.applicationContext.getSystemService(Context.INPUT_SERVICE) as InputManager
        inputManager.registerInputDeviceListener(deviceListener, null)
        rescan()
    }

    fun rescan() {
        if (!::inputManager.isInitialized) return
        var left = false
        var right = false
        val unassigned = mutableListOf<InputDevice>()

        for (id in inputManager.inputDeviceIds) {
            val device = inputManager.getInputDevice(id) ?: continue
            if (device.isVirtual) continue
            if (JoyConIds.isVirtualGamepad(device.name, device.vendorId, device.productId)) continue

            val isGamepad = (device.sources and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                (device.sources and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
            if (!isGamepad) continue

            val explicitRole = if (device.vendorId == JoyConIds.VENDOR_NINTENDO) {
                JoyConIds.roleFor(device.productId)
            } else {
                JoyConIds.inferRoleFromName(device.name)
            }

            when (explicitRole) {
                JoyConRole.LEFT -> left = true
                JoyConRole.RIGHT -> right = true
                null -> unassigned.add(device)
            }
        }

        for (dev in unassigned) {
            if (!left) {
                left = true
            } else if (!right) {
                right = true
            }
        }

        _state.value = NativeConnectionState(left, right)
    }
}
