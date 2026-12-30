# Mouse Droid

This is a repo for my project of building my first RC Vehicle: a Mouse Droid from Star Wars!

This revision follows the mirrored six-wire ribbons on the four-wheel sled. Each L298N drives one side.

## Components

- Arduino HERO (Uno)
- Two L298N driver modules and four DC gearmotors
- KY-022 IR receiver and generic IR remote with a CR2025 battery
- Zeee 2200 mAh 50C 7.4 V 16.28 Wh lithium polymer battery

## HERO wiring

Use **Arduino Uno** for the 16 MHz ATmega328P HERO. Install **IRremote** by Armin Joachimsmeyer (4.x). The pin numbers below follow the labels printed on each L298N.

| Driver | ENA | IN1 | IN2 | IN3 | IN4 | ENB |
|---|---|---|---|---|---|---|
| Right | D2 | D3 | D4 | D5 | D6 | D7 |
| Left | D13 | D12 | D11 | D10 | D9 | D8 |

- Remove both **ENA** and **ENB** jumper caps on each driver. Connect the signal pins to the HERO. The separate 5V-EN regulator jumper controls logic power.
- Connect both driver grounds, HERO ground and the motor supply negative together. Keep motor current off the HERO and breadboard. Check motor voltage and current limits before connecting the 7.4 V Zeee 2S pack.
- Connect KY-022 **S** to **A0**, **+** to **5V**, and **−** to **GND**. D0 and D1 remain available for serial.
- Disconnect motor power during upload, reset, opening Serial Monitor and IR-only testing. D13 is left ENA and can pulse during boot. Both sketches disable IR LED feedback and start with all enables low.

## Bench check

1. With motor power disconnected, load [ir_test](ir_test/ir_test.ino) and open Serial Monitor at 9600 baud. Check the command bytes below, especially STOP.
2. Load [controls](controls/controls.ino). Open Serial Monitor at 9600 baud with a newline or carriage return. Wait for the ready message.
3. Raise all four wheels clear of the bench and keep the motor power disconnect accessible. Once power and wiring are verified, turn on motor power. Send `SPEED 120`, then `FWD` briefly, then `STOP`. Check the direction of each wheel. Cut motor power immediately if a wheel stalls or motion is unexpected.
4. If a wheel runs backwards, disconnect motor power and flip only its `forwardOnFirst` boolean in the sketch. Channel A is OUT1/2, B is OUT3/4. The assumed layout is left A front, left B rear, right A rear and right B front. Identify each motor by tracing its actual output wires.
5. Test reverse and both pivot turns with the wheels still raised. Check STOP via the remote and over serial before a floor test.

## Commands

| Serial | IR command | Motion |
|---|---|---|
| `FWD` | `0x18` | Both sides forward |
| `REV` | `0x52` | Both sides reverse |
| `LEFT` | `0x08` | Left reverses, right advances |
| `RIGHT` | `0x5A` | Left advances, right reverses |
| `STOP` | `0x1C` | Brake, ramp to zero, disable bridges |
| `SPEED 0` to `SPEED 255` | — | Set common duty target, default 150 |

Motion continues after releasing a button. Send **STOP** to cancel motion. A speed of zero retains the selected direction, so raising speed again resumes that motion.

## Speed control

[The L298](https://www.st.com/resource/en/datasheet/l298.pdf) enables each motor channel when its EN input is high. The HERO's D2, D7, D8 and D13 lack [hardware PWM](https://support.arduino.cc/hc/en-us/articles/9350537961500-Use-PWM-output-with-Arduino). Timer1 interrupts switch all four EN signals together at a nominal 250 Hz. The software uses the same duty for every wheel, as in the original sketch. Interrupts may slightly shift individual pulse edges.

Leave Timer1 dedicated to the motors. Timer0 supplies Arduino timekeeping and [IRremote](https://github.com/Arduino-IRremote/Arduino-IRremote) uses its default Timer2. The code assumes the exact pin map above. Moving any enable wire requires matching firmware changes.
