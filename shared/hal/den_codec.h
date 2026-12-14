/* den_codec.h — the CS42L55 stereo codec: power, rate, volume, mute.
 *
 * §11.10 fixes what the three volume stages are for, and this module is the
 * middle one: **the volume the person turns is the analog headphone stage**
 * (`HPxVOL`, registers 1Ah/1Bh). The digital master stage stays at 0 dB, because
 * §11.10 makes it headroom and not a second knob, and the line output stays
 * powered down, because a dock that attenuates twice is worse than a quiet dock.
 *
 * The codec is a separate chip on the PMU's I2C bus, at address 0x94. That is
 * the 8-bit form the S5L8702 controller puts on the wire; `den_i2c_write` and
 * `den_i2c_read` take exactly that form (the PMU's own constant, 0xE6, is the
 * same 8-bit shape). The supply and the master clock are not on the bus at all:
 * LDO4 is a PMU register (0x34, 0x2E + (3 << 1)) and the codec's MCLK is CLKCON3,
 * and both are reached here through the modules that own them.
 *
 * Everything written below is the donor's (`ipod6g/cscodec-6g.c`,
 * `drivers/audio/cs42l55.c`, `export/cs42l55.h`), including the thirteen
 * registers whose meaning the donor itself does not know and which it writes
 * under the comment "Ask Cirrus or maybe Apple what the hell this means". They
 * are carried as the donor carries them (§16.6): a value with no meaning is
 * still a value the chip needs, and inventing a better one is not an option.
 */
#ifndef DEN_CODEC_H_INCLUDED
#define DEN_CODEC_H_INCLUDED

#include <stdint.h>

#include "den_err.h"
#include "den_pmu.h"

/* The codec's I2C address, 8-bit write form. Source: the donor's
 * `cscodec_write()` writes 0x94 to the same controller. */
#define DEN_CODEC_I2C_ADDRESS 0x94u

/* The nominal span of the headphone stage, in whole decibels of attenuation:
 * 0x00 is 0 dB and the donor's bottom step is −60 dB (register 0x44).
 * Source: `cs42l55.h` HPACTL_HPxVOL and `vol_tenthdb2hw()`, whose comment notes
 * the datasheet measures the bottom step at about −58 dB. §11.10 says the
 * person's ladder comes from a measurement, and that measurement is still on
 * §14.7's bench list; until it lands this is the datasheet's nominal 1 dB
 * span, labelled as such rather than presented as ours. */
#define DEN_CODEC_ATTEN_DB_MAX 60u

/* The ceiling a volume limit puts on the analog stage, in decibels of
 * attenuation. §11.10: "the volume limit is a ceiling on the analog stage's
 * register value", and every stage after it can only attenuate further.
 * The 20 dB is this HAL's bound, not a measurement: a limit quiet enough to
 * matter and loud enough to hear. The settings row that chooses it (§4.7)
 * owns the real number, and this constant is the one place to change when it
 * does. */
#define DEN_CODEC_VOLUME_LIMIT_DB 20u

typedef struct den_codec
{
    den_pmu *pmu;            /* owns the bus and the supply rail */
    uint32_t sample_rate_hz;
    uint32_t bus_writes;     /* codec-register writes that completed */
    uint8_t  volume;         /* the knob, 0..255, as last set */
    uint8_t  limit_enabled;  /* nonzero: the ceiling above is in force */
    uint8_t  muted;          /* the master mute bit, as last set */
    uint8_t  initialised;
    uint8_t  mclk_8mhz;      /* nonzero: CLKCON3 is 8 MHz (32 kHz path) */
} den_codec;

/* Map the 0..255 knob to the value the two headphone registers take.
 *
 * 255 is 0 dB and 0 is −60 dB, evenly in whole decibels; the result is the
 * register's 7-bit two's-complement attenuation field. With `limit_enabled`
 * nonzero the result is clamped to at least DEN_CODEC_VOLUME_LIMIT_DB of
 * attenuation, so no knob position can exceed the ceiling.
 *
 * Integer multiply and shift only: no divide, no float (§1.2, §11.4). It is a
 * public function so the settings screen and the suite read the same mapping
 * the driver writes — one implementation of one ladder (§3.1.2). */
uint8_t den_codec_volume_register(uint8_t vol_255, uint8_t limit_enabled);

/* Bring the codec up from cold: LDO4 on, MCLK on, reset pulsed, the hidden
 * registers unlocked and loaded, the output stage configured, and the master
 * mute left **engaged**.
 *
 * The mute is deliberate. Init is not the moment sound should start: the volume
 * knob has not been set and the first frame has not been queued. Leaving the
 * master mute on means the only step between silence and sound is
 * `den_codec_set_mute(codec, 0)`, which is exactly the pause/resume the design
 * asks for (§11.10, §11.13) — no software fade, no pop.
 *
 * The codec is left at 44.1 kHz and volume 0 (the quietest step). Returns
 * DEN_ERR_ARGUMENT for a NULL or an uninitialised PMU, and the bus's error if a
 * register write failed; on failure `initialised` is left 0 and the operator may
 * retry. */
den_err den_codec_init(den_codec *codec, den_pmu *pmu);

/* Select the codec's sample rate. 44100 and 48000 are the two §11.1 names as
 * native; 32000 is §11.5's 8 MHz MCLK path: the codec is programmed in its
 * 48 kHz mode (CLKCTL2 0x09) while CLKCON3 selects the 8 MHz clock, giving
 * 32 kHz LRCK with no converter in the firmware. Anything else is
 * DEN_ERR_UNSUPPORTED, because a rate the codec is not clocked for is not a
 * rate this path can play. The caller mutes first — the donor's own comment
 * says "Disable output before calling this function".
 *
 * Switching to or from 32000 masks MCLK via CLKCON3 bit 15, writes the new
 * selection, waits 100 us and releases the mask, as Rockbox's
 * `pcm-s5l8702.c` `sink_set_freq()` does. `sample_rate_hz` records the stream
 * rate requested (32000, not the codec's 48 kHz mode). */
den_err den_codec_set_rate(den_codec *codec, uint32_t sample_rate_hz);

/* Set the analog volume. `vol_255` is the knob, `limit_enabled` the ceiling.
 * Writes HPACTL and HPBCTL; MSTxVOL stays at 0 dB (§11.10). Returns
 * DEN_ERR_STATE before init and the bus's error on failure. */
den_err den_codec_set_volume(den_codec *codec, uint8_t vol_255,
                             uint8_t limit_enabled);

/* Engage or release the master mute (PLAYCTL's two mute bits). The DSP block
 * stays powered down: nothing in this tree uses the codec's tone control, and
 * §11.11's equaliser is software. Idempotent. */
den_err den_codec_set_mute(den_codec *codec, uint8_t muted);

/* Shut the codec down in the donor's order: mute, mute both outputs, power the
 * codec block down, hold reset, stop MCLK, drop LDO4. Idempotent — a second
 * call is DEN_OK, because a shutdown path that reports a hardware fault on the
 * second pass is a shutdown path nobody can use. */
den_err den_codec_power_off(den_codec *codec);

#endif /* DEN_CODEC_H_INCLUDED */
