package com.eastonseidel.joyncon.joycon

import com.eastonseidel.joyncon.model.JoyConRole
import com.eastonseidel.joyncon.model.LogicalOutput
import com.eastonseidel.joyncon.model.MappingEntry
import com.eastonseidel.joyncon.model.RawCodeType

object JoyConIds {
    const val VENDOR_NINTENDO = 0x057e
    const val PRODUCT_JOYCON_L = 0x2006
    const val PRODUCT_JOYCON_R = 0x2007
    const val PRODUCT_PRO_CONTROLLER = 0x2009
    const val VIRTUAL_VENDOR = 0x0ee2
    const val VIRTUAL_PRODUCT = 0x0001

    fun roleFor(productId: Int): JoyConRole? = when (productId) {
        PRODUCT_JOYCON_L -> JoyConRole.LEFT
        PRODUCT_JOYCON_R -> JoyConRole.RIGHT
        else -> null
    }

    fun isVirtualGamepad(name: String, vendorId: Int, productId: Int): Boolean {
        if (vendorId == VIRTUAL_VENDOR && productId == VIRTUAL_PRODUCT) return true
        return name.contains("JoynCon Virtual", ignoreCase = true)
    }

    fun inferRoleFromName(name: String): JoyConRole? {
        val lower = name.trim().lowercase()
        if (lower == "atom r" || lower.endsWith(" r") || lower.contains("(r)") ||
            lower.contains("right") || lower.contains("_r") || lower.contains("-r")
        ) {
            return JoyConRole.RIGHT
        }
        if (lower == "atom l" || lower == "turtle beach atom" || lower.endsWith(" l") ||
            lower.contains("(l)") || lower.contains("left") || lower.contains("_l") || lower.contains("-l")
        ) {
            return JoyConRole.LEFT
        }
        return null
    }
}

object DefaultMapping {
    private const val BTN_SOUTH = 0x130
    private const val BTN_EAST = 0x131
    private const val BTN_NORTH = 0x133
    private const val BTN_WEST = 0x134
    private const val BTN_TL = 0x136
    private const val BTN_TR = 0x137
    private const val BTN_TL2 = 0x138
    private const val BTN_TR2 = 0x139
    private const val BTN_SELECT = 0x13a
    private const val BTN_START = 0x13b
    private const val BTN_MODE = 0x13c
    private const val BTN_THUMBL = 0x13d
    private const val BTN_THUMBR = 0x13e
    private const val BTN_DPAD_UP = 0x220
    private const val BTN_DPAD_DOWN = 0x221
    private const val BTN_DPAD_LEFT = 0x222
    private const val BTN_DPAD_RIGHT = 0x223

    private const val ABS_X = 0x00
    private const val ABS_Y = 0x01
    private const val ABS_Z = 0x02
    private const val ABS_RX = 0x03
    private const val ABS_RY = 0x04
    private const val ABS_RZ = 0x05
    private const val ABS_HAT0X = 0x10
    private const val ABS_HAT0Y = 0x11

    val entries: List<MappingEntry> = buildList {
        // Left Module (Turtle Beach Atom / Left Controller)
        add(key(JoyConRole.LEFT, BTN_DPAD_UP, LogicalOutput.DPAD_UP))
        add(key(JoyConRole.LEFT, BTN_DPAD_DOWN, LogicalOutput.DPAD_DOWN))
        add(key(JoyConRole.LEFT, BTN_DPAD_LEFT, LogicalOutput.DPAD_LEFT))
        add(key(JoyConRole.LEFT, BTN_DPAD_RIGHT, LogicalOutput.DPAD_RIGHT))
        add(abs(JoyConRole.LEFT, ABS_HAT0X, LogicalOutput.DPAD_LEFT))
        add(abs(JoyConRole.LEFT, ABS_HAT0Y, LogicalOutput.DPAD_UP))
        add(key(JoyConRole.LEFT, BTN_TL, LogicalOutput.BUMPER_L))
        add(key(JoyConRole.LEFT, BTN_TL2, LogicalOutput.TRIGGER_ZL_AXIS))
        add(abs(JoyConRole.LEFT, ABS_Z, LogicalOutput.TRIGGER_ZL_AXIS))
        add(key(JoyConRole.LEFT, BTN_SELECT, LogicalOutput.BUTTON_MINUS))
        add(key(JoyConRole.LEFT, BTN_THUMBL, LogicalOutput.STICK_L_CLICK))
        add(abs(JoyConRole.LEFT, ABS_X, LogicalOutput.LEFT_STICK_X))
        add(abs(JoyConRole.LEFT, ABS_Y, LogicalOutput.LEFT_STICK_Y))

        // Right Module (Atom R / Right Controller)
        add(key(JoyConRole.RIGHT, BTN_SOUTH, LogicalOutput.BUTTON_A))
        add(key(JoyConRole.RIGHT, BTN_EAST, LogicalOutput.BUTTON_B))
        add(key(JoyConRole.RIGHT, BTN_NORTH, LogicalOutput.BUTTON_X))
        add(key(JoyConRole.RIGHT, BTN_WEST, LogicalOutput.BUTTON_Y))
        add(key(JoyConRole.RIGHT, BTN_TR, LogicalOutput.BUMPER_R))
        add(key(JoyConRole.RIGHT, BTN_TR2, LogicalOutput.TRIGGER_ZR_AXIS))
        add(abs(JoyConRole.RIGHT, ABS_RZ, LogicalOutput.TRIGGER_ZR_AXIS))
        add(key(JoyConRole.RIGHT, BTN_START, LogicalOutput.BUTTON_PLUS))
        add(key(JoyConRole.RIGHT, BTN_MODE, LogicalOutput.BUTTON_HOME))
        add(key(JoyConRole.RIGHT, BTN_THUMBR, LogicalOutput.STICK_R_CLICK))
        add(abs(JoyConRole.RIGHT, ABS_RX, LogicalOutput.RIGHT_STICK_X))
        add(abs(JoyConRole.RIGHT, ABS_RY, LogicalOutput.RIGHT_STICK_Y))
    }

    private fun key(role: JoyConRole, code: Int, output: LogicalOutput) =
        MappingEntry(role, RawCodeType.KEY, code, output)

    private fun abs(role: JoyConRole, code: Int, output: LogicalOutput) =
        MappingEntry(role, RawCodeType.ABS, code, output)
}
