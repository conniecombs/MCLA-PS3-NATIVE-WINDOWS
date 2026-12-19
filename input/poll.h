/* Included once, inside the SDK's guarded host-poll section. libio retains
   ownership of masks, pressure-mode packets, scripted input and endianness. */
MclaPad host[MCLA_PORTS];
_Static_assert(MCLA_PORTS == PAD_MAX_HOST_PORTS, "Host port count changed");
if (!mcla_input_sample(host)) {
    pad_poll_xinput();
    /* The SDK skips empty XInput slots for up to a second. Clear the
       previous keyboard trigger pressure before its focus check. */
    if (!s_host_state[0].connected) pad_host_release(&s_host_state[0]);
} else {
    for (int index = 0; index < MCLA_PORTS; ++index) {
        const MclaPad* sample = &host[index];
        PadHostState* out = &s_host_state[index];
        pad_host_release(out);
        out->connected = sample->connected;
        out->analog_lx = sample->lx;
        out->analog_ly = sample->ly;
        out->analog_rx = sample->rx;
        out->analog_ry = sample->ry;
        out->trigger_l2 = sample->l2;
        out->trigger_r2 = sample->r2;
        out->buttons = sample->buttons;
        out->press_up       = (out->buttons & CELL_PAD_CTRL_UP)       ? 255 : 0;
        out->press_down     = (out->buttons & CELL_PAD_CTRL_DOWN)     ? 255 : 0;
        out->press_left     = (out->buttons & CELL_PAD_CTRL_LEFT)     ? 255 : 0;
        out->press_right    = (out->buttons & CELL_PAD_CTRL_RIGHT)    ? 255 : 0;
        out->press_l1       = (out->buttons & CELL_PAD_CTRL_L1)       ? 255 : 0;
        out->press_r1       = (out->buttons & CELL_PAD_CTRL_R1)       ? 255 : 0;
        out->press_cross    = (out->buttons & CELL_PAD_CTRL_CROSS)    ? 255 : 0;
        out->press_circle   = (out->buttons & CELL_PAD_CTRL_CIRCLE)   ? 255 : 0;
        out->press_square   = (out->buttons & CELL_PAD_CTRL_SQUARE)   ? 255 : 0;
        out->press_triangle = (out->buttons & CELL_PAD_CTRL_TRIANGLE) ? 255 : 0;
    }
}
