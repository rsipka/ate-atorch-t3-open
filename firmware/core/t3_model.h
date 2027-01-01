/*
 * ATORCH T3 Open Firmware — Meter Model Selection
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * The build targets the T3 unless T3_MODEL_XT369P or T3_MODEL_B50 is defined
 * (MODEL=XT369P or MODEL=B50 scripts/build_f1.sh).
 * XT369P values come from disassembling its stock V2.0.3 firmware; voltage, current direction and
 * a 1 A load were checked on one meter. B50 values come from its stock V2.0.2 firmware;
 * only its current direction was checked on a meter. The host scripts recognise a build by the
 * "ATORCH,<model>," text of its *IDN? reply.
 */
#ifndef T3_MODEL_H
#define T3_MODEL_H

#ifdef T3_MODEL_XT369P

#define T3_MODEL_NAME           "XT369P"
#define T3_MODEL_SHORT          "XT"
#define T3_BLE_NAME             "XT_MTR"
#define T3_MODEL_VBUS_LSB_V     0.0026042f  /* ~2.083:1 divider * 1.25 mV/LSB, ~85.3 V full scale */
#define T3_MODEL_IBUS_LSB_A     0.0016688f  /* 2.5 uV/LSB / ~1.5 mOhm, ~54.7 A full scale */
#define T3_MODEL_DEADBAND_UA    2000U       /* stock hides readings below 2 mA (~1.2 LSB) */
#define T3_MODEL_HAS_USB_DATA   0           /* no D+/D- inputs; a port C pin is a model strap */
#define T3_MODEL_BARO_SETS_DIR  0           /* stock ignores the barometer type for direction */
#define T3_MODEL_I_REVERSED     1U          /* stock always reads the shunt like a BMP280 T3 */
/* The accelerometer sits turned over about its Y axis: stock negates X; Z follows from the geometry */
#define T3_MODEL_ACC_XZ_SIGN    (-1)
/* The graph history holds V and I in 16 bits, and I is signed: 1 mV and 1 mA steps would clip at 65.5 V
 * and 32.8 A. 2 mV and 2 mA are still about one LSB of the sensor. */
#define T3_MODEL_GRAPH_VI_DIV   2
#define T3_MODEL_GRAPH_P_DIV    80U         /* mW per step of the min/max power history, up to 5.2 kW */
#define T3_MODEL_HAS_TOUCH      1
#define T3_MODEL_HAS_MOTOR      1

#elif defined(T3_MODEL_B50)

#define T3_MODEL_NAME           "B50"
#define T3_MODEL_SHORT          "B50"
#define T3_BLE_NAME             "B50_MTR"
#define T3_MODEL_VBUS_LSB_V     0.0026042f  /* same divider as the XT369P, ~85.3 V full scale */
#define T3_MODEL_IBUS_LSB_A     0.0005168f  /* 5 mOhm shunt, ~16.9 A full scale */
#define T3_MODEL_DEADBAND_UA    1000U       /* as stock */
#define T3_MODEL_HAS_USB_DATA   0           /* no D+/D- inputs; a port C pin is a model strap */
#define T3_MODEL_BARO_SETS_DIR  0
#define T3_MODEL_I_REVERSED     0U          /* checked on a meter: opposite to the XT369P */
#define T3_MODEL_ACC_XZ_SIGN    1           /* not known yet: check LEVEL on a meter */
#define T3_MODEL_GRAPH_VI_DIV   2           /* 1 mV steps would clip at 65.5 V */
#define T3_MODEL_GRAPH_P_DIV    25U         /* up to 1.6 kW */
#define T3_MODEL_HAS_TOUCH      0           /* worked with two keys, see t3_keys.h */
#define T3_MODEL_HAS_MOTOR      0           /* the pads for a vibration motor are empty */

#else

#define T3_MODEL_NAME           "T3"
#define T3_MODEL_SHORT          "T3"
#define T3_BLE_NAME             "T3_MTR"
#define T3_MODEL_VBUS_LSB_V     0.0016123f  /* ~1.29:1 divider * 1.25 mV/LSB */
#define T3_MODEL_IBUS_LSB_A     0.0005f     /* 2.5 uV/LSB / 5 mOhm = 0.5 mA/LSB */
#define T3_MODEL_DEADBAND_UA    1000U
#define T3_MODEL_HAS_USB_DATA   1
#define T3_MODEL_BARO_SETS_DIR  1
#define T3_MODEL_I_REVERSED     0U          /* unless a BMP280 is found */
#define T3_MODEL_ACC_XZ_SIGN    1
#define T3_MODEL_GRAPH_VI_DIV   1           /* mV and mA per step of the graph history */
#define T3_MODEL_GRAPH_P_DIV    10U
#define T3_MODEL_HAS_TOUCH      1
#define T3_MODEL_HAS_MOTOR      1

#endif

#endif /* T3_MODEL_H */
