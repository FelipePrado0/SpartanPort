//! The combat HUD at the screen's edges past 16:9 (spec 3.3.0 item 3), on the bytes of `R_UI.WAD`
//! before the pause menu's patch moves them.
//!
//! The HUD is authored for orthographic cameras 32 units wide (18 high at 16:9). Past 16:9 the wide
//! resolution patches (caves 0 to 2) widen every 2D camera by k = aspect / (16/9), so the HUD keeps
//! its size, but its pieces stay in the 16:9 middle. Here each edge piece (meters, weapon icons, orb,
//! god and hit counters, tutorial box, the side and paired button prompts and the lights that shade
//! them) moves away from the centre by 16 (k - 1), keeping its 16:9 distance from the edge, and the
//! screen-sized quads (fades, pause and Power Up darkening) widen to the frame. Sizes taller than 16:9
//! (16:10, 4:3) keep the 2D cameras' width, so their view reaches past the HUD at the top and
//! bottom, ky = (16/9) / aspect times as high: there the screen quads and the side prompts' edge
//! flashes stretch up and down by ky, and the pieces near the top or bottom move out by 9 (ky - 1),
//! keeping their 16:9 distance from that edge. Everything is found by
//! its record or mesh name plus its original value, so another version of the game, or an already
//! patched copy, is left alone and counted.
//!
//! The edge layout (anchors, their original values, the paired prompts' joints, the screen quads and
//! the edge flashes) is adapted from cuesta4's GOW3rehooked, `src/patches/display_hooks.cpp`
//! (https://github.com/cuesta4/GOW3rehooked), GPL-2.0-or-later.

/// The HUD's half width at 16:9, in its camera's units.
const HALF_WIDTH: f32 = 16.0;
/// Its half height.
const HALF_HEIGHT: f32 = 9.0;
/// The combat HUD camera's width in `R_UI.WAD`.
const CAMERA_WIDTH: f32 = 32.0;
/// HUD scale range, percent (`spartanport.ini` `hud_scale`).
pub const SCALE_MIN: u32 = 50;
pub const SCALE_MAX: u32 = 150;
pub const SCALE_NEUTRAL: u32 = 100;
/// Pieces this far from the middle, up or down, are near the top or bottom edge: with a HUD scale
/// they keep their distance from it (the hit counter and the side prompts, near the middle, stay).
const NEAR_EDGE_Y: f32 = 3.0;

/// The layout for one render size and HUD scale.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Layout {
    /// How much wider than 16:9 the picture is (1 at 16:9 and narrower).
    k: f32,
    /// How much taller than 16:9 the picture is (1 at 16:9 and wider).
    ky: f32,
    /// HUD scale, percent.
    percent: u32,
    /// The HUD stays in the 16:9 middle (`hud_centered`); the screen-wide fades still widen.
    centred: bool,
}

/// The width the combat HUD's camera gets for a HUD scale (percent), marked one unit up for the F7
/// hook (`src/hud_hook.h`): 32.0 one unit up at 100%, the game's width with the old mark.
pub fn combat_mark(percent: u32) -> u32 {
    (CAMERA_WIDTH / scale_of(percent)).to_bits() + 1
}

fn scale_of(percent: u32) -> f32 {
    percent.clamp(SCALE_MIN, SCALE_MAX) as f32 / 100.0
}

impl Layout {
    /// The layout of a `width` x `height` picture with the HUD at `percent` (clamped to 50 to 150);
    /// 16:9 keeps the game's layout, as do sizes within 1% of 16:9 (the even render sizes of the
    /// upscalers), unless the scale changes. Taller sizes only stretch the screen quads.
    pub fn new(width: u32, height: u32, percent: u32) -> Self {
        let k = if width == 0 || height == 0 {
            1.0
        } else {
            (width as f32 / height as f32) / (16.0 / 9.0)
        };
        Self {
            k: if k > 1.01 { k } else { 1.0 },
            ky: if k < 1.0 / 1.01 { 1.0 / k } else { 1.0 },
            percent: percent.clamp(SCALE_MIN, SCALE_MAX),
            centred: false,
        }
    }

    /// The game's own layout.
    pub fn neutral() -> Self {
        Self {
            k: 1.0,
            ky: 1.0,
            percent: SCALE_NEUTRAL,
            centred: false,
        }
    }

    pub fn is_neutral(&self) -> bool {
        self.k == 1.0 && self.ky == 1.0 && self.percent == SCALE_NEUTRAL
    }

    fn scale(&self) -> f32 {
        scale_of(self.percent)
    }

    /// The combat HUD camera's half width over its 16:9 one: the frame's k, over the HUD scale.
    fn combat_x(&self) -> f32 {
        self.k / self.scale()
    }

    /// How far the edge pieces move out (in when negative), in the camera's units.
    pub fn dx(&self) -> f32 {
        HALF_WIDTH * self.combat_x() - HALF_WIDTH
    }

    /// Keeps the HUD in the 16:9 middle (`spartanport.ini` `hud_centered`).
    pub fn centred(self, on: bool) -> Self {
        Self {
            centred: on,
            ..self
        }
    }

    /// How far the HUD pieces move out: to the frame's edges, or only by the HUD scale when
    /// centred (the wider camera then shows them in its 16:9 middle).
    pub fn anchor_dx(&self) -> f32 {
        if self.centred {
            HALF_WIDTH / self.scale() - HALF_WIDTH
        } else {
            self.dx()
        }
    }

    /// How far the pieces near the top and bottom move out, in the camera's units: to a taller
    /// frame's edges (unless centred, which keeps the HUD in the 16:9 middle) and by the HUD scale.
    pub fn dy(&self) -> f32 {
        let ky = if self.centred { 1.0 } else { self.ky };
        HALF_HEIGHT * ky / self.scale() - HALF_HEIGHT
    }

    /// How much the side prompts' edge flashes, authored 18 high, grow to reach the top and bottom
    /// of the combat HUD camera's view in a frame taller than 16:9: its ky, over the HUD scale.
    /// 1 at 16:9 and wider, where they stay as the game has them.
    fn flash_y(&self) -> f32 {
        if self.ky == 1.0 {
            1.0
        } else {
            self.ky / self.scale()
        }
    }

    /// The width bits of the combat HUD's camera, marked for F7.
    pub fn mark(&self) -> u32 {
        combat_mark(self.percent)
    }

    /// Wider or taller than 16:9: the title screen's copy of `SHELL.WAD` is needed.
    pub fn wide(&self) -> bool {
        self.k != 1.0 || self.ky != 1.0
    }

    /// What the title screen's copy records: only the picture's shape moves it.
    pub fn title_key(&self) -> String {
        if self.ky != 1.0 {
            format!("title ky {:.4}", self.ky)
        } else {
            format!("title k {:.4}", self.k)
        }
    }

    /// What the copy's stamp records, so a new size or scale rebuilds it.
    pub fn key(&self) -> String {
        let centred = if self.centred { " centred" } else { "" };
        let taller = if self.ky != 1.0 {
            format!(" ky {:.4}", self.ky)
        } else {
            String::new()
        };
        format!(
            "hud k {:.4}{taller} scale {}%{centred}",
            self.k, self.percent
        )
    }
}

/// What [`apply`] found: (found, expected) per kind.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Report {
    pub anchors: (usize, usize),
    pub quads: (usize, usize),
    pub flash_vertices: usize,
}

impl Report {
    /// Every anchor and screen quad found: the only case [`apply`]'s result is used.
    pub fn complete(&self) -> bool {
        self.anchors.0 == self.anchors.1 && self.quads.0 == self.quads.1
    }

    /// The Log line.
    pub fn line(&self, layout: &Layout) -> String {
        format!(
            "HUD layout: {}/{} anchors, {}/{} screen quads, {} edge flash vertices ({})",
            self.anchors.0,
            self.anchors.1,
            self.quads.0,
            self.quads.1,
            self.flash_vertices,
            layout.key()
        )
    }
}

/// Edge pieces of the combat HUD: record name and its x (record + 0x9c, float bits). Each moves away
/// from the centre by its sign. R_UI keeps them in camera space and the engine derives the local
/// transforms when it attaches them, so a frame and every part of it move alike, and so do the
/// lights (GroupStart) that shade them, which left behind leave them dull.
const ANCHORS: [(&str, u32); 53] = [
    ("GroupStart", 0xc139_8b44), // the meters' lights
    ("GroupStart", 0xc11e_7122),
    ("GroupStart", 0xc1af_27f0),
    ("GroupStart", 0xc146_57a8), // the weapon icons' lights
    ("GroupStart", 0xc146_63f1),
    ("GroupStart", 0xc147_1412),
    ("GroupStart", 0xc147_9653),
    ("GroupStart", 0x4148_9b3d), // the god meter's
    ("GroupStart", 0x4141_999a), // the right side prompts'
    ("GroupStart", 0xc144_e9e2), // the left stick's
    ("goblmainmeter", 0xc143_a090),
    ("goblhealthmeter", 0xc132_a29c),
    ("goblhealthmeterfill", 0xc132_a29c),
    ("goblhealthfxdrain", 0xc132_a29c),
    ("goblhealthfxdrainex", 0xc132_a29c),
    ("goblhealthmeterupgrade", 0xc131_1eb8),
    ("goblmagicmeter", 0xc132_a29c),
    ("goblmagicmeterfill", 0xc132_a29c),
    ("goblmagicfxdrain", 0xc132_a29c),
    ("goblmagicfxdrainex", 0xc132_a29c),
    ("goblmagicmeterupgrade", 0xc131_1eb8),
    ("goblitemmeter", 0xc132_a29c),
    ("goblitemmeterfill", 0xc132_a29c),
    ("goblitemfxdrain", 0xc132_a29c),
    ("goblitemmeterupgrade", 0xc131_1eb8),
    ("goblwepiconwhip", 0xc143_a090),
    ("goblwepiconhook", 0xc143_a090),
    ("goblwepiconblade", 0xc143_a090),
    ("goblwepiconcestus", 0xc143_a090),
    ("goorbcounter", 0xc12d_0000),
    ("goorbcounterfx", 0xc135_1eb8),
    ("gogodmeter", 0x4148_9b3d),
    ("gohitcounter", 0x4148_0000),
    ("gohitcounterfx", 0x4148_0000),
    // Prompts near the sides (the centred ones stay centred) and the tutorial box.
    ("gopb_squarebg", 0xc15a_0000),
    ("gopb_squarebtn", 0xc15a_0000),
    ("gopb_squarebtnfail", 0xc15a_0000),
    ("gopb_squarebtnwin", 0xc15a_0000),
    ("gopb_circlebg", 0x415a_0000),
    ("gopb_circlebtn", 0x415a_0000),
    ("gopb_circlebtnwin", 0x415a_0000),
    ("gopb_circlebtnfail", 0x415a_0000),
    ("gopb_circlesmashbg", 0x4130_0000),
    ("gopb_circlesmash", 0x4130_0000),
    ("gopb_circleholdtext", 0x4119_560f),
    ("gopb_leftstickbg", 0xc130_0000),
    ("gopb_leftstick", 0xc130_0000),
    ("gopb_firesbgr1", 0x412f_c91d),
    ("gopb_firesbgl1", 0xc12f_bc02),
    ("gopb_r1btnstatic", 0x4130_0000),
    ("gopb_r1holdtext", 0x4130_0000),
    ("gopb_firesbgr1b", 0x4130_0000),
    ("gomsgdstutorial", 0xc134_0000),
];

/// The combo rating and its orb bonus sit beside the hit counter, on the right, though their x is
/// negative: they move right.
const RIGHT_ANCHORS: [(&str, u32); 2] =
    [("gohitbonus", 0xbe4c_cccd), ("gohitbonusorb", 0xc04c_cccd)];

/// One joint of a paired prompt (L1/R1, L2/R2): its x in the model record, in the clip's
/// translation track (a half float when `half` is set: its original bits) and in the clip's
/// skeleton, and the side it moves to.
struct Joint {
    model: usize,
    translation: usize,
    skeleton: usize,
    x: u32,
    side: f32,
    half: u16,
}

/// Each paired prompt's buttons and their fire move together, in the model and in the animation:
/// (model record, clip record, joints).
const PAIRED_PROMPTS: [(&str, &str, [Joint; 4]); 2] = [
    (
        "gopb_l1_r1",
        "ANM_pb_l1_r1",
        [
            Joint {
                model: 0x478,
                translation: 0x2a0,
                skeleton: 0x568,
                x: 0x412f_c710,
                side: 1.0,
                half: 0,
            }, // R1
            Joint {
                model: 0x4b8,
                translation: 0x2ac,
                skeleton: 0x598,
                x: 0xc12f_bda4,
                side: -1.0,
                half: 0,
            }, // L1
            Joint {
                model: 0x4f8,
                translation: 0x2b8,
                skeleton: 0x5c8,
                x: 0xc018_f5c3,
                side: 1.0,
                half: 0,
            }, // R1's fire
            Joint {
                model: 0x538,
                translation: 0x2c4,
                skeleton: 0x5f8,
                x: 0xc1c3_0572,
                side: -1.0,
                half: 0,
            }, // L1's flash
        ],
    ),
    (
        "gopb_l2_r2",
        "ANM_pb_l2_r2",
        [
            Joint {
                model: 0x3f8,
                translation: 0x2a4,
                skeleton: 0x4f8,
                x: 0x412f_8139,
                side: 1.0,
                half: 0,
            }, // R2
            Joint {
                model: 0x438,
                translation: 0x2b0,
                skeleton: 0x528,
                x: 0xc130_90ef,
                side: -1.0,
                half: 0,
            }, // L2
            Joint {
                model: 0x478,
                translation: 0x312,
                skeleton: 0x558,
                x: 0x4130_0000,
                side: 1.0,
                half: 0x4980,
            }, // R2's fire
            Joint {
                model: 0x4b8,
                translation: 0x318,
                skeleton: 0x588,
                x: 0xc130_0000,
                side: -1.0,
                half: 0xc980,
            }, // L2's fire
        ],
    ),
];

/// A screen-sized quad: the mesh it is in (found between the two copies of its name), its 16:9 centre
/// x, half width, half height (float bits; 0 for a quad matched by x only) and depth (bits).
struct Quad {
    mesh: &'static str,
    centre: f32,
    half_width: u32,
    half_height: u32,
    depth: u32,
    kind: QuadKind,
}

#[derive(Clone, Copy, PartialEq)]
enum QuadKind {
    /// The combat HUD camera's: both axes checked; fitted to that camera's whole view (wider past
    /// 16:9, taller below it, and with the HUD scale both ways).
    Fade,
    /// Both axes checked; widened (or made taller) about its centre.
    Backdrop,
    /// x checked only; widened with its texture repeating further when tiled.
    Strip { tiled: bool },
    /// The Power Up popup's darkening, in a 3D view: its corners are `half_width`/`half_height` x
    /// bits and y bits pairs (left, right, bottom, top); widened (or made taller) about its centre.
    View {
        left: u32,
        right: u32,
        bottom: u32,
        top: u32,
    },
}

const fn bits(value: f32) -> u32 {
    value.to_bits()
}

const QUADS: [Quad; 11] = [
    // The combat HUD camera's own: its fade out, the zone report's and the pickup's fade (one of the
    // last two is the fade to black into the Power Up menu).
    Quad {
        mesh: "MG_20743d53_0",
        centre: 0.0,
        half_width: bits(16.0),
        half_height: bits(9.0),
        depth: bits(0.0),
        kind: QuadKind::Fade,
    },
    Quad {
        mesh: "MG_dad833e9_0",
        centre: 0.0,
        half_width: bits(16.0),
        half_height: bits(9.0),
        depth: bits(0.0),
        kind: QuadKind::Fade,
    },
    Quad {
        mesh: "MG_b3856aa1_0",
        centre: 0.0,
        half_width: bits(16.0),
        half_height: bits(9.0),
        depth: bits(0.0),
        kind: QuadKind::Fade,
    },
    // The pause camera's: darkening and vignette, display settings and brightness backdrops, the quit
    // confirmation (38.4 by 21.6) with its key-pattern strip, the options' text mask.
    Quad {
        mesh: "MG_f99c80cd_0",
        centre: 0.0,
        half_width: bits(16.0),
        half_height: bits(9.0),
        depth: bits(0.8),
        kind: QuadKind::Backdrop,
    },
    Quad {
        mesh: "MG_f99c80cd_0",
        centre: 0.0,
        half_width: bits(16.0),
        half_height: bits(9.0),
        depth: bits(-0.5),
        kind: QuadKind::Backdrop,
    },
    Quad {
        mesh: "MG_751e3a7_0",
        centre: 400.0,
        half_width: bits(16.0),
        half_height: bits(9.0),
        depth: bits(-82.0),
        kind: QuadKind::Backdrop,
    },
    Quad {
        mesh: "MG_fd721b3d_0",
        centre: 0.0,
        half_width: bits(16.0),
        half_height: bits(9.0),
        depth: bits(0.0),
        kind: QuadKind::Backdrop,
    },
    Quad {
        mesh: "MG_9f07000d_0",
        centre: 400.0,
        half_width: bits(400.0 - 380.8),
        half_height: bits(10.8),
        depth: bits(0.0),
        kind: QuadKind::Backdrop,
    },
    Quad {
        mesh: "MG_9f07000d_0",
        centre: 400.0,
        half_width: bits(16.0),
        half_height: 0,
        depth: 0,
        kind: QuadKind::Strip { tiled: true },
    },
    Quad {
        mesh: "MG_ebdc91c_0",
        centre: 0.0,
        half_width: 0x4181_9e22,
        half_height: 0,
        depth: 0,
        kind: QuadKind::Strip { tiled: false },
    },
    Quad {
        mesh: "MG_eb9f9e4c_0",
        centre: 0.0,
        half_width: 0,
        half_height: 0,
        depth: 0,
        kind: QuadKind::View {
            left: 0xc3e1_2a0f,
            right: 0xc3e0_0b57,
            bottom: 0x3f1e_9a04,
            top: 0x3ff0_94b0,
        },
    },
];

/// The top and bottom edge flashes of the centred prompts (gopb_trianglebg, gopb_xbg) span
/// x = +-16.2 at z = -0.2 in their meshes: their outer vertices follow the edges.
const FLASH_X: u32 = 0x4181_999a;
const FLASH_Z: u32 = 0xbe4c_cc00;
/// The side edge flashes (gopb_squarebg, gopb_circlebg, their records at y = 0) span y = +-9 at the
/// same z: their top and bottom vertices follow the top and bottom of the view.
const SIDE_FLASH_Y: u32 = 0x4110_0000;

/// Centred prompts near the top or bottom edge: record name and its y (record + 0xa0, float bits).
/// Only a HUD scale or a frame taller than 16:9 moves them, up or down by their sign, keeping their
/// distance from that edge.
const CENTRED: [(&str, u32); 37] = [
    ("gopb_trianglebg", 0x40ec_0000),
    ("gopb_trianglebtn", 0x40ec_0000),
    ("gopb_trianglebtnwin", 0x40ec_0000),
    ("gopb_trianglebtnfail", 0x40ec_0000),
    ("gopb_xbg", 0xc0e8_0000),
    ("gopb_xbtn", 0xc0e8_0000),
    ("gopb_xbtnwin", 0xc0e8_0000),
    ("gopb_xbtnfail", 0xc0e8_0000),
    ("gopb_l1_r1", 0x40ca_0000),
    ("gopb_l2_r2", 0x40c0_ef0b),
    ("gopb_l3bg", 0xc0e8_0000),
    ("gopb_r3bg", 0xc0e8_0000),
    ("gopb_l3_r3", 0xc0e8_0000),
    ("gopb_360cwbg", 0xc0a0_0000),
    ("gopb_360cw", 0xc0a0_0000),
    ("gopb_360cwwin", 0xc0a0_0000),
    ("gopb_360cwfail", 0xc0a0_0000),
    ("gopb_360ccwbg", 0xc0a0_0000),
    ("gopb_360ccw", 0xc0a0_0000),
    ("gopb_360ccwwin", 0xc0a0_0000),
    ("gopb_360ccwfail", 0xc0a0_0000),
    ("gopb_up180cwbg", 0xc0a0_0000),
    ("gopb_up180cw", 0xc0a0_0000),
    ("gopb_up180cwwin", 0xc0a0_0000),
    ("gopb_up180cwfail", 0xc0a0_0000),
    ("gopb_up180ccwbg", 0xc0a0_0000),
    ("gopb_up180ccw", 0xc0a0_0000),
    ("gopb_up180ccwwin", 0xc0a0_0000),
    ("gopb_up180ccwfail", 0xc0a0_0000),
    ("gopb_down180cwbg", 0xc0a0_0000),
    ("gopb_down180cw", 0xc0a0_0000),
    ("gopb_down180cwwin", 0xc0a0_0000),
    ("gopb_down180cwfail", 0xc0a0_0000),
    ("gopb_down180ccwbg", 0xc0a0_0000),
    ("gopb_down180ccw", 0xc0a0_0000),
    ("gopb_down180ccwwin", 0xc0a0_0000),
    ("gopb_down180ccwfail", 0xc0a0_0000),
];

/// The combat HUD's camera: its name, its width (32.0) and its 2D flag byte (0x40), as
/// `pause_menu::mark_combat_hud` finds it.
const CAMERA: &str = "CAM_HUDCombatCam";
const CAMERA_WIDTH_AT: usize = 0x1b0;
const CAMERA_FLAGS_AT: usize = 0x169;

const VERTEX: usize = 20;

fn get(data: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_le_bytes(data.get(at..at + 4)?.try_into().ok()?))
}

fn set(data: &mut [u8], at: usize, value: f32) {
    data[at..at + 4].copy_from_slice(&value.to_le_bytes());
}

/// Where each name in `names` starts in `data` as a NUL-terminated string, in order.
fn find_names<'n>(
    data: &[u8],
    names: &[&'n str],
) -> std::collections::HashMap<&'n str, Vec<usize>> {
    let mut found: std::collections::HashMap<&str, Vec<usize>> = std::collections::HashMap::new();
    let mut first = [false; 256];
    for name in names {
        first[name.as_bytes()[0] as usize] = true;
    }
    for at in 0..data.len() {
        if !first[data[at] as usize] {
            continue;
        }
        for name in names {
            let end = at + name.len();
            if data.get(at..end) == Some(name.as_bytes()) && data.get(end) == Some(&0) {
                found.entry(name).or_default().push(at);
            }
        }
    }
    found
}

/// The nearest half float to `value` (normal range; what the clips hold).
fn half(value: f32) -> u16 {
    let bits = value.to_bits();
    let sign = ((bits >> 16) & 0x8000) as u16;
    let exponent = ((bits >> 23) & 0xff) as i32 - 127 + 15;
    if value == 0.0 || exponent <= 0 {
        return sign;
    }
    let mantissa = bits & 0x7f_ffff;
    let mut out = ((exponent as u32) << 10) | (mantissa >> 13);
    let rest = mantissa & 0x1fff;
    if rest > 0x1000 || (rest == 0x1000 && out & 1 == 1) {
        out += 1;
    }
    sign | out.min(0x7bff) as u16
}

/// Moves the combat HUD's edge pieces and widens the screen quads of `data` (a whole `R_UI.WAD`) for
/// `layout`; nothing changes for the neutral layout, nor where a name or value does not match.
pub fn apply(data: &mut [u8], layout: &Layout) -> Report {
    let mut report = Report {
        anchors: (
            0,
            ANCHORS.len() + RIGHT_ANCHORS.len() + PAIRED_PROMPTS.len() * 4 * 3 + CENTRED.len() + 1,
        ),
        quads: (0, QUADS.len()),
        flash_vertices: 0,
    };
    if layout.is_neutral() {
        return report;
    }
    // The screen-edge flash follows the frame; the HUD pieces follow `anchor_dx`.
    let (dx, dy, flash_dx) = (layout.anchor_dx(), layout.dy(), layout.dx());
    let mut names: Vec<&str> = ANCHORS
        .iter()
        .chain(&RIGHT_ANCHORS)
        .chain(&CENTRED)
        .map(|(n, _)| *n)
        .collect();
    names.extend(PAIRED_PROMPTS.iter().flat_map(|(m, c, _)| [*m, *c]));
    names.extend(QUADS.iter().map(|q| q.mesh));
    names.push(CAMERA);
    names.sort_unstable();
    names.dedup();
    let found = find_names(data, &names);
    let at = |name: &str| found.get(name).map(Vec::as_slice).unwrap_or(&[]);

    // A field of the first record `name` that still holds `original`.
    let field = |data: &[u8], name: &str, offset: usize, original: u32| {
        at(name)
            .iter()
            .map(|record| record + offset)
            .find(|&f| get(data, f) == Some(original))
    };
    // In a taller frame the edge pieces only move up or down, so in a patched copy they still hold
    // their original x: the centred prompts, moved by the same `dy`, tell it from the game's file.
    let mut centred = CENTRED.iter().filter(|(n, _)| !at(n).is_empty()).peekable();
    if dy != 0.0
        && centred.peek().is_some()
        && centred.all(|&(n, y)| field(data, n, 0xa0, y).is_none())
    {
        return report;
    }
    // A piece near the top or bottom edge keeps its distance from it (HUD scale, taller frame).
    let lift = |data: &mut [u8], y_at: usize| {
        let y = f32::from_bits(get(data, y_at).unwrap_or(0));
        if y.abs() >= NEAR_EDGE_Y {
            set(data, y_at, y + y.signum() * dy);
        }
    };
    let anchors = ANCHORS
        .iter()
        .map(|&(n, x)| (n, x, if f32::from_bits(x) < 0.0 { -1.0 } else { 1.0 }))
        .chain(RIGHT_ANCHORS.iter().map(|&(n, x)| (n, x, 1.0)));
    for (name, x, side) in anchors {
        if let Some(f) = field(data, name, 0x9c, x) {
            set(data, f, f32::from_bits(x) + side * dx);
            lift(data, f + 4);
            report.anchors.0 += 1;
        }
    }
    for &(name, y) in &CENTRED {
        if let Some(f) = field(data, name, 0xa0, y) {
            lift(data, f);
            report.anchors.0 += 1;
        }
    }
    // The camera: narrower for a bigger HUD, wider for a smaller one, marked for F7 (at 100% the
    // pause menu's patch marks it).
    let camera = at(CAMERA).iter().copied().find(|&record| {
        get(data, record + CAMERA_WIDTH_AT) == Some(CAMERA_WIDTH.to_bits())
            && data
                .get(record + CAMERA_FLAGS_AT)
                .is_some_and(|f| f & 0x40 != 0)
    });
    if let Some(record) = camera {
        if layout.percent != SCALE_NEUTRAL {
            let w = record + CAMERA_WIDTH_AT;
            data[w..w + 4].copy_from_slice(&layout.mark().to_le_bytes());
        }
        report.anchors.0 += 1;
    }
    for (model, clip, joints) in &PAIRED_PROMPTS {
        for joint in joints {
            let moved = f32::from_bits(joint.x) + joint.side * dx;
            for (name, offset) in [(*model, joint.model), (*clip, joint.skeleton)] {
                if let Some(f) = field(data, name, offset, joint.x) {
                    set(data, f, moved);
                    report.anchors.0 += 1;
                }
            }
            let translation = at(clip)
                .iter()
                .map(|record| record + joint.translation)
                .find(|&f| {
                    if joint.half != 0 {
                        data.get(f..f + 2) == Some(&joint.half.to_le_bytes()[..])
                    } else {
                        get(data, f) == Some(joint.x)
                    }
                });
            if let Some(f) = translation {
                if joint.half != 0 {
                    data[f..f + 2].copy_from_slice(&half(moved).to_le_bytes());
                } else {
                    set(data, f, moved);
                }
                report.anchors.0 += 1;
            }
        }
    }
    report.quads.0 = fit_quads(data, &QUADS, &found, layout);
    let flash_y = layout.flash_y();
    let mut i = 0;
    while i + 12 <= data.len() {
        if get(data, i + 8) == Some(FLASH_Z) {
            if get(data, i).is_some_and(|x| x & 0x7fff_ffff == FLASH_X) {
                let x = f32::from_bits(get(data, i).unwrap_or(0));
                set(data, i, x + x.signum() * flash_dx);
                report.flash_vertices += 1;
            } else if flash_y != 1.0
                && get(data, i + 4).is_some_and(|y| y & 0x7fff_ffff == SIDE_FLASH_Y)
            {
                let y = f32::from_bits(get(data, i + 4).unwrap_or(0));
                set(data, i + 4, y * flash_y);
                report.flash_vertices += 1;
            }
        }
        i += 4;
    }
    report
}

/// The title screen's `SHELL.WAD`.
pub const TITLE_WAD: &str = "EXEC/WAD/PS4_LE/SHELL.WAD";

/// The title screen's screen-sized quads in `SHELL.WAD`, 32.08 by 18.05 (a little past the 2D
/// camera's 32 by 18): the darkening over the 3D scene (`UIForegroundAG`, textured), the fade to
/// black (`UIBlackFrameAG`) and the costume menu's backdrop; and the lightning flashes over the scene
/// (`UILightningAG`, an additive and a subtractive quad 17.25 by 9.70 that its joint `zjlightning`
/// scales by 1.86 to the same size, about the screen's centre). They widen to the frame like the
/// pause menu's; the HUD scale never reaches the title.
const TITLE_QUADS: [Quad; 4] = [
    Quad {
        mesh: "MG_3a17dc07_0",
        centre: 400.0,
        half_width: 0x4180_5530,
        half_height: 0x4110_5fd6,
        depth: bits(-89.5),
        kind: QuadKind::Backdrop,
    },
    Quad {
        mesh: "MG_dad1382c_0",
        centre: 400.0,
        half_width: 0x4180_5530,
        half_height: 0x4110_5fd6,
        depth: bits(-88.0),
        kind: QuadKind::Backdrop,
    },
    Quad {
        mesh: "MG_5484eb42_0",
        centre: 0.0,
        half_width: 0x4180_5530,
        half_height: 0x4110_5fd6,
        depth: bits(-1.0),
        kind: QuadKind::Backdrop,
    },
    Quad {
        mesh: "MG_559eb56e_0",
        centre: 0.0,
        half_width: 0x4109_fe02,
        half_height: 0x409b_3dc2,
        depth: bits(0.0),
        kind: QuadKind::Backdrop,
    },
];

/// How many screen quads the title screen has.
pub const TITLE_QUAD_COUNT: usize = TITLE_QUADS.len();

/// Fits the title screen's darkening and fades of `data` (a whole `SHELL.WAD`) to a frame wider or
/// taller than 16:9: (quads found, expected); nothing changes at 16:9.
pub fn apply_title(data: &mut [u8], layout: &Layout) -> (usize, usize) {
    if !layout.wide() {
        return (0, TITLE_QUADS.len());
    }
    let names: Vec<&str> = TITLE_QUADS.iter().map(|q| q.mesh).collect();
    let found = find_names(data, &names);
    (
        fit_quads(data, &TITLE_QUADS, &found, layout),
        TITLE_QUADS.len(),
    )
}

/// Fits every quad of `quads` found between the two copies of its mesh's name: how many were.
fn fit_quads(
    data: &mut [u8],
    quads: &[Quad],
    found: &std::collections::HashMap<&str, Vec<usize>>,
    layout: &Layout,
) -> usize {
    let mut count = 0;
    for quad in quads {
        let copies = found.get(quad.mesh).map(Vec::as_slice).unwrap_or(&[]);
        let (Some(&start), Some(&end)) = (copies.first(), copies.get(1)) else {
            continue;
        };
        let mut fitted = false;
        let mut vertex = start + (4 - start % 4) % 4;
        while vertex + 4 * VERTEX <= end {
            if fit(data, vertex, quad, layout) {
                fitted = true;
                vertex += 4 * VERTEX;
            } else {
                vertex += 4;
            }
        }
        count += usize::from(fitted);
    }
    count
}

/// Widens the quad at `at` when its 4 vertices (and the UVs after them, for a strip) are `quad`'s.
fn fit(data: &mut [u8], at: usize, quad: &Quad, layout: &Layout) -> bool {
    let xy = |data: &[u8], i: usize| {
        (
            get(data, at + i * VERTEX),
            get(data, at + i * VERTEX + 4),
            get(data, at + i * VERTEX + 8),
        )
    };
    let matches = |data: &[u8], i: usize| {
        let (Some(x), Some(y), Some(z)) = xy(data, i) else {
            return false;
        };
        let (x, y) = (f32::from_bits(x), f32::from_bits(y));
        match quad.kind {
            QuadKind::Fade | QuadKind::Backdrop => {
                (x - quad.centre).abs().to_bits() == quad.half_width
                    && y.abs().to_bits() == quad.half_height
                    && z == quad.depth
            }
            QuadKind::Strip { .. } => (x - quad.centre).abs().to_bits() == quad.half_width,
            QuadKind::View {
                left,
                right,
                bottom,
                top,
            } => {
                (x.to_bits() == left || x.to_bits() == right)
                    && (y.to_bits() == bottom || y.to_bits() == top)
            }
        }
    };
    if !(0..4).all(|i| matches(data, i)) {
        return false;
    }
    let centre = match quad.kind {
        QuadKind::View { left, right, .. } => (f32::from_bits(left) + f32::from_bits(right)) / 2.0,
        _ => quad.centre,
    };
    let middle = match quad.kind {
        QuadKind::View { bottom, top, .. } => (f32::from_bits(bottom) + f32::from_bits(top)) / 2.0,
        _ => 0.0,
    };
    // The combat HUD's camera follows the HUD scale both ways; the pause and 3D ones only the frame.
    // Strips are bands across the screen: only their width follows it.
    let (k, ky) = match quad.kind {
        QuadKind::Fade => (layout.combat_x(), layout.ky / layout.scale()),
        QuadKind::Strip { .. } => (layout.k, 1.0),
        _ => (layout.k, layout.ky),
    };
    if let QuadKind::Strip { tiled: true } = quad.kind {
        let uv = at + 4 * VERTEX;
        let us: Vec<f32> = (0..4)
            .filter_map(|i| get(data, uv + i * 8))
            .map(f32::from_bits)
            .collect();
        if us.len() < 4 {
            return false;
        }
        let middle = (us.iter().copied().fold(f32::INFINITY, f32::min)
            + us.iter().copied().fold(f32::NEG_INFINITY, f32::max))
            / 2.0;
        for (i, u) in us.iter().enumerate() {
            set(data, uv + i * 8, middle + (u - middle) * k);
        }
    }
    for i in 0..4 {
        let x = f32::from_bits(get(data, at + i * VERTEX).unwrap_or(0));
        set(data, at + i * VERTEX, centre + (x - centre) * k);
        if ky != 1.0 {
            let y = f32::from_bits(get(data, at + i * VERTEX + 4).unwrap_or(0));
            set(data, at + i * VERTEX + 4, middle + (y - middle) * ky);
        }
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A record: the name, then `fields` (offset, float bits) in a 0x700-byte body.
    fn record(name: &str, fields: &[(usize, u32)]) -> Vec<u8> {
        let mut out = vec![0u8; 0x700];
        out[..name.len()].copy_from_slice(name.as_bytes());
        for &(at, value) in fields {
            out[at..at + 4].copy_from_slice(&value.to_le_bytes());
        }
        out
    }

    /// A mesh 0xe0 bytes long: its name, the quad at 0x40, its name again at 0xc0.
    fn quad_mesh(mesh: &str, vertices: [(f32, f32, f32); 4]) -> Vec<u8> {
        let mut out = vec![0u8; 0x40];
        out[..mesh.len()].copy_from_slice(mesh.as_bytes());
        for (x, y, z) in vertices {
            let mut vertex = [0u8; VERTEX];
            vertex[..4].copy_from_slice(&x.to_le_bytes());
            vertex[4..8].copy_from_slice(&y.to_le_bytes());
            vertex[8..12].copy_from_slice(&z.to_le_bytes());
            out.extend_from_slice(&vertex);
        }
        out.extend_from_slice(&[0u8; 0x30]);
        out.extend_from_slice(mesh.as_bytes());
        out.resize(0xe0, 0);
        out
    }

    /// The title's lightning quad, in its joint's space.
    fn lightning() -> [(f32, f32, f32); 4] {
        let (w, h) = (f32::from_bits(0x4109_fe02), f32::from_bits(0x409b_3dc2));
        [(-w, -h, 0.0), (w, h, 0.0), (w, -h, 0.0), (-w, h, 0.0)]
    }

    fn x_at(data: &[u8], name: &str, offset: usize) -> f32 {
        let at = find_names(data, &[name])[name][0];
        f32::from_bits(get(data, at + offset).unwrap())
    }

    #[test]
    fn sizes_other_than_16_9_move_the_hud_to_their_edges() {
        assert!(Layout::new(1920, 1080, 100).is_neutral());
        // An upscaler's even 16:9, and the built-in 1360x768.
        assert!(Layout::new(1904, 1072, 100).is_neutral());
        assert!(Layout::new(1360, 768, 100).is_neutral());
        // Taller sizes: nothing moves sideways; the pieces near the top and bottom move out to the
        // taller view's edges, unless the HUD is kept in the 16:9 middle.
        for (w, h, dy) in [
            (1280, 800, 1.0),
            (1280, 960, 3.0),
            (1080, 1920, 9.0 * 256.0 / 81.0 - 9.0),
        ] {
            let layout = Layout::new(w, h, 100);
            assert!(!layout.is_neutral() && layout.wide());
            assert!(layout.dx() == 0.0 && layout.anchor_dx() == 0.0);
            assert!((layout.dy() - dy).abs() < 1e-4, "{w}x{h}: {}", layout.dy());
            assert_eq!(layout.centred(true).dy(), 0.0);
        }
        assert!((Layout::new(1280, 800, 50).dy() - 11.0).abs() < 1e-4);
        assert!((Layout::new(2560, 1080, 100).dx() - 16.0 / 3.0).abs() < 1e-4);
        assert!((Layout::new(3440, 1440, 100).dx() - (9.0 * 3440.0 / 1440.0 - 16.0)).abs() < 1e-4);
        assert!((Layout::new(5120, 1440, 100).dx() - 16.0).abs() < 1e-4);
    }

    #[test]
    fn edge_pieces_move_out_by_their_side_and_keep_their_distance_from_the_edge() {
        let mut data = [
            record(
                "goblhealthmeter",
                &[(0x9c, 0xc132_a29c), (0xa0, 7.0f32.to_bits())],
            ),
            record("GroupStart", &[(0x9c, 0x1234_5678)]), // another light: stays
            record("GroupStart", &[(0x9c, 0x4148_9b3d)]),
            record("gopb_circlebg", &[(0x9c, 0x415a_0000)]),
            record("gohitbonus", &[(0x9c, 0xbe4c_cccd)]),
            record("gopb_trianglebg", &[(0x9c, 0xbad7_0002)]), // centred: stays
        ]
        .concat();
        let before = data.clone();
        let layout = Layout::new(5120, 1440, 100); // k 2: the 16:9 frame's edges at +-32
        let dx = layout.dx();
        assert!((dx - 16.0).abs() < 1e-4);
        let report = apply(&mut data, &layout);
        assert_eq!(
            x_at(&data, "goblhealthmeter", 0x9c),
            f32::from_bits(0xc132_a29c) - dx
        );
        assert_eq!(x_at(&data, "goblhealthmeter", 0xa0), 7.0);
        assert_eq!(x_at(&data, "gopb_circlebg", 0x9c), 13.625 + dx);
        assert_eq!(
            x_at(&data, "gohitbonus", 0x9c),
            f32::from_bits(0xbe4c_cccd) + dx
        );
        assert_eq!(get(&data, 0x700 + 0x9c), Some(0x1234_5678));
        assert_eq!(
            f32::from_bits(get(&data, 0xe00 + 0x9c).unwrap()),
            f32::from_bits(0x4148_9b3d) + dx
        );
        assert_eq!(get(&data, 0x2300 + 0x9c), Some(0xbad7_0002));
        assert_eq!(report.anchors.0, 4);
        // A second run finds nothing left to move: the copy is never moved twice.
        let mut again = data.clone();
        assert_eq!(apply(&mut again, &layout).anchors.0, 0);
        assert_eq!(again, data);
        // 16:9 leaves every byte.
        let mut same = before.clone();
        assert_eq!(apply(&mut same, &Layout::new(1920, 1080, 100)).anchors.0, 0);
        assert_eq!(same, before);
    }

    #[test]
    fn paired_prompts_move_in_the_model_and_the_clip_with_half_floats() {
        let mut data = [
            record("gopb_l2_r2", &[(0x3f8, 0x412f_8139), (0x478, 0x4130_0000)]),
            record(
                "ANM_pb_l2_r2",
                &[
                    (0x2a4, 0x412f_8139),
                    (0x4f8, 0x412f_8139),
                    (0x558, 0x4130_0000),
                ],
            ),
        ]
        .concat();
        data[0x700 + 0x312..0x700 + 0x314].copy_from_slice(&0x4980u16.to_le_bytes());
        let layout = Layout::new(2560, 1080, 100);
        let report = apply(&mut data, &layout);
        let dx = layout.dx();
        assert!((dx - 16.0 / 3.0).abs() < 1e-4);
        let r2 = f32::from_bits(0x412f_8139) + dx;
        assert_eq!(x_at(&data, "gopb_l2_r2", 0x3f8), r2);
        assert_eq!(x_at(&data, "ANM_pb_l2_r2", 0x2a4), r2);
        assert_eq!(x_at(&data, "ANM_pb_l2_r2", 0x4f8), r2);
        assert_eq!(x_at(&data, "gopb_l2_r2", 0x478), 11.0 + dx);
        assert_eq!(
            &data[0x700 + 0x312..0x700 + 0x314],
            &half(11.0 + dx).to_le_bytes()
        );
        assert_eq!(report.anchors.0, 6);
    }

    #[test]
    fn half_floats_round_to_nearest() {
        assert_eq!(half(11.0), 0x4980);
        assert_eq!(half(-11.0), 0xc980);
        assert_eq!(half(1.0), 0x3c00);
        assert_eq!(half(16.0 + 16.0 / 3.0), 0x4d55);
        assert_eq!(half(0.0), 0);
    }

    #[test]
    fn screen_quads_widen_to_the_frame_and_only_in_their_mesh() {
        let full = [
            (-16.0, 9.0, 0.0),
            (16.0, -9.0, 0.0),
            (16.0, 9.0, 0.0),
            (-16.0, -9.0, 0.0),
        ];
        let mut data = [
            quad_mesh("MG_20743d53_0", full),
            quad_mesh("MG_12345678_0", full), // the video's 32 by 18 quad: stays
            quad_mesh("MG_f99c80cd_0", full.map(|(x, y, _)| (x, y, 0.8))),
        ]
        .concat();
        let report = apply(&mut data, &Layout::new(3440, 1440, 100));
        let k = (3440.0f32 / 1440.0) / (16.0 / 9.0);
        let x = |mesh: usize| f32::from_bits(get(&data, mesh * 0xe0 + 0x40).unwrap());
        assert_eq!(x(0), -16.0 * k);
        assert_eq!(x(1), -16.0);
        assert_eq!(x(2), -16.0 * k);
        assert_eq!(f32::from_bits(get(&data, 0x40 + 4).unwrap()), 9.0);
        assert_eq!(report.quads, (2, QUADS.len()));
    }

    #[test]
    fn screen_quads_grow_taller_below_16_9_and_strips_keep_their_height() {
        let full = [
            (-16.0, 9.0, 0.0),
            (16.0, -9.0, 0.0),
            (16.0, 9.0, 0.0),
            (-16.0, -9.0, 0.0),
        ];
        let view = [
            (
                f32::from_bits(0xc3e1_2a0f),
                f32::from_bits(0x3f1e_9a04),
                0.0,
            ),
            (
                f32::from_bits(0xc3e0_0b57),
                f32::from_bits(0x3f1e_9a04),
                0.0,
            ),
            (
                f32::from_bits(0xc3e1_2a0f),
                f32::from_bits(0x3ff0_94b0),
                0.0,
            ),
            (
                f32::from_bits(0xc3e0_0b57),
                f32::from_bits(0x3ff0_94b0),
                0.0,
            ),
        ];
        let strip_hw = f32::from_bits(0x4181_9e22);
        let strip = [
            (-strip_hw, 2.0, 0.0),
            (strip_hw, 2.0, 0.0),
            (-strip_hw, 3.0, 0.0),
            (strip_hw, 3.0, 0.0),
        ];
        let mut data = [
            quad_mesh("MG_20743d53_0", full),
            quad_mesh("MG_f99c80cd_0", full.map(|(x, y, _)| (x, y, 0.8))),
            quad_mesh("MG_eb9f9e4c_0", view),
            quad_mesh("MG_ebdc91c_0", strip),
            quad_mesh("MG_12345678_0", full), // another mesh: stays
        ]
        .concat();
        let layout = Layout::new(1280, 800, 100);
        let ky = 1.0 / ((1280.0f32 / 800.0) / (16.0 / 9.0));
        apply(&mut data, &layout);
        let at = |mesh: usize, vertex: usize, axis: usize| {
            f32::from_bits(get(&data, mesh * 0xe0 + 0x40 + vertex * VERTEX + axis * 4).unwrap())
        };
        // The HUD fade and the pause darkening reach the top and bottom; their width stays.
        assert_eq!(at(0, 0, 0), -16.0);
        assert!((at(0, 0, 1) - 9.0 * ky).abs() < 1e-4, "{}", at(0, 0, 1));
        assert!((at(1, 1, 1) + 9.0 * ky).abs() < 1e-4);
        assert_eq!(at(1, 1, 0), 16.0);
        // The Power Up view grows about its own middle.
        let (bottom, top) = (f32::from_bits(0x3f1e_9a04), f32::from_bits(0x3ff0_94b0));
        let middle = (bottom + top) / 2.0;
        assert!((at(2, 0, 1) - (middle + (bottom - middle) * ky)).abs() < 1e-4);
        assert!((at(2, 2, 1) - (middle + (top - middle) * ky)).abs() < 1e-4);
        assert_eq!(at(2, 0, 0), f32::from_bits(0xc3e1_2a0f));
        // A strip keeps its band; another mesh is left alone.
        assert_eq!((at(3, 0, 1), at(3, 2, 1)), (2.0, 3.0));
        assert_eq!(at(4, 0, 1), 9.0);
        assert_eq!(layout.key(), "hud k 1.0000 ky 1.1111 scale 100%");
    }

    #[test]
    fn title_quads_grow_taller_below_16_9() {
        let hw = f32::from_bits(0x4180_5530);
        let hh = f32::from_bits(0x4110_5fd6);
        let mut data = quad_mesh(
            "MG_5484eb42_0",
            [
                (-hw, -hh, -1.0),
                (hw, hh, -1.0),
                (hw, -hh, -1.0),
                (-hw, hh, -1.0),
            ],
        );
        let layout = Layout::new(1280, 800, 100);
        assert_eq!(apply_title(&mut data, &layout), (1, 4));
        let ky = 1.0 / ((1280.0f32 / 800.0) / (16.0 / 9.0));
        assert_eq!(f32::from_bits(get(&data, 0x40).unwrap()), -hw);
        let y = f32::from_bits(get(&data, 0x40 + 4).unwrap());
        assert!((y + hh * ky).abs() < 1e-4, "{y}");
        assert_eq!(layout.title_key(), "title ky 1.1111");
    }

    #[test]
    fn title_quads_widen_to_the_frame_only_past_16_9() {
        let hw = f32::from_bits(0x4180_5530);
        let hh = f32::from_bits(0x4110_5fd6);
        let at = |c: f32, z: f32| {
            [
                (c - hw, -hh, z),
                (c + hw, hh, z),
                (c + hw, -hh, z),
                (c - hw, hh, z),
            ]
        };
        let mut data = [
            quad_mesh("MG_3a17dc07_0", at(400.0, -89.5)),
            quad_mesh("MG_dad1382c_0", at(400.0, -88.0)),
            quad_mesh("MG_5484eb42_0", at(0.0, -1.0)),
            quad_mesh("MG_559eb56e_0", lightning()),
            quad_mesh("MG_12345678_0", at(0.0, -1.0)), // another mesh: stays
        ]
        .concat();
        let before = data.clone();
        assert_eq!(
            apply_title(&mut data, &Layout::new(1920, 1080, 150)),
            (0, 4)
        );
        assert_eq!(data, before);
        let layout = Layout::new(3440, 1440, 50);
        assert!(layout.wide() && !Layout::new(1920, 1080, 150).wide());
        assert_eq!(apply_title(&mut data, &layout), (4, 4));
        let k = (3440.0f32 / 1440.0) / (16.0 / 9.0);
        let x = |mesh: usize| f32::from_bits(get(&data, mesh * 0xe0 + 0x40).unwrap());
        assert!((x(0) - (400.0 - hw * k)).abs() < 1e-3, "{}", x(0));
        assert!((x(1) - (400.0 - hw * k)).abs() < 1e-3);
        assert_eq!(x(2), -hw * k); // the HUD scale never reaches the title
        assert_eq!(x(3), -f32::from_bits(0x4109_fe02) * k);
        assert_eq!(x(4), -hw);
        assert_eq!(f32::from_bits(get(&data, 0x40 + 4).unwrap()), -hh);
        // Never widened twice.
        assert_eq!(apply_title(&mut data, &layout).0, 0);
        assert_eq!(layout.title_key(), "title k 1.3438");
    }

    #[test]
    fn edge_flashes_reach_the_edges() {
        let mut data = vec![0u8; 48];
        for (at, x) in [(0, 0x4181_999au32), (24, 0xc181_999a)] {
            data[at..at + 4].copy_from_slice(&x.to_le_bytes());
            data[at + 8..at + 12].copy_from_slice(&FLASH_Z.to_le_bytes());
        }
        let layout = Layout::new(5120, 1440, 100);
        let report = apply(&mut data, &layout);
        let dx = layout.dx();
        assert_eq!(
            f32::from_bits(get(&data, 0).unwrap()),
            f32::from_bits(0x4181_999a) + dx
        );
        assert_eq!(
            f32::from_bits(get(&data, 24).unwrap()),
            -f32::from_bits(0x4181_999a) - dx
        );
        assert_eq!(report.flash_vertices, 2);
    }

    #[test]
    fn side_edge_flashes_reach_the_top_and_bottom_of_a_taller_view() {
        // A side flash's corners (y = +-9), a top flash's outer vertex and a vertex at another z.
        let vertices = [
            (0xc01b_3333u32, 0x4110_0000u32, FLASH_Z),
            (0x4051_6873, 0xc110_0000, FLASH_Z),
            (0x4181_999a, 0x3ffc_cccd, FLASH_Z),
            (0xc01b_3333, 0x4110_0000, 0),
        ];
        let mut data = Vec::new();
        for (x, y, z) in vertices {
            for v in [x, y, z, 0, 0x7fff_7fff] {
                data.extend_from_slice(&v.to_le_bytes());
            }
        }
        let original = data.clone();
        let y = |data: &[u8], i: usize| f32::from_bits(get(data, i * VERTEX + 4).unwrap());
        // 16:9 and wider: the side flashes already reach the top and bottom.
        let report = apply(&mut data, &Layout::new(3440, 1440, 100));
        assert_eq!(report.flash_vertices, 1);
        assert_eq!(y(&data, 0), 9.0);
        data.clone_from(&original);
        let report = apply(&mut data, &Layout::new(1280, 800, 100));
        assert_eq!(report.flash_vertices, 3);
        assert!((y(&data, 0) - 10.0).abs() < 1e-4, "{}", y(&data, 0));
        assert!((y(&data, 1) + 10.0).abs() < 1e-4);
        assert_eq!(get(&data, 2 * VERTEX + 4), Some(0x3ffc_cccd)); // the top flash: its prompt moves
        assert_eq!(get(&data, 2 * VERTEX), Some(0x4181_999a)); // nothing to widen at 16:10
        assert_eq!(y(&data, 3), 9.0);
        // With a HUD scale, to the scaled camera's view.
        data.clone_from(&original);
        apply(&mut data, &Layout::new(1280, 800, 125));
        assert!((y(&data, 0) - 8.0).abs() < 1e-4, "{}", y(&data, 0));
        // At 16:9 and wider a HUD scale leaves their height as it is.
        for (w, h) in [(1920, 1080), (3440, 1440)] {
            data.clone_from(&original);
            apply(&mut data, &Layout::new(w, h, 125));
            assert_eq!((y(&data, 0), y(&data, 1)), (9.0, -9.0));
        }
    }

    #[test]
    fn at_16_10_the_pieces_near_the_top_and_bottom_keep_their_distance_from_them() {
        let mut data = [
            record(
                "goblhealthmeter",
                &[(0x9c, 0xc132_a29c), (0xa0, 7.025f32.to_bits())],
            ),
            record(
                "gohitcounter",
                &[(0x9c, 0x4148_0000), (0xa0, 1.0f32.to_bits())],
            ),
            record(
                "gopb_trianglebg",
                &[(0x9c, 0xbad7_0002), (0xa0, 0x40ec_0000)],
            ),
            record("gopb_xbg", &[(0x9c, 0), (0xa0, 0xc0e8_0000)]),
            record("gopb_squarebg", &[(0x9c, 0xc15a_0000), (0xa0, 0)]),
        ]
        .concat();
        let report = apply(&mut data, &Layout::new(1280, 800, 100));
        assert_eq!(report.anchors.0, 5);
        // Up by one unit (the view is 20 high), sideways not at all.
        assert_eq!(
            x_at(&data, "goblhealthmeter", 0x9c),
            f32::from_bits(0xc132_a29c)
        );
        assert!((x_at(&data, "goblhealthmeter", 0xa0) - 8.025).abs() < 1e-4);
        assert!((x_at(&data, "gopb_trianglebg", 0xa0) - 8.375).abs() < 1e-4);
        assert!((x_at(&data, "gopb_xbg", 0xa0) + 8.25).abs() < 1e-4);
        // Near the middle: stays.
        assert_eq!(x_at(&data, "gohitcounter", 0xa0), 1.0);
        assert_eq!(
            x_at(&data, "gopb_squarebg", 0x9c),
            f32::from_bits(0xc15a_0000)
        );
        assert_eq!(x_at(&data, "gopb_squarebg", 0xa0), 0.0);
        // A second run finds a patched copy: nothing moves twice.
        let mut again = data.clone();
        assert_eq!(apply(&mut again, &Layout::new(1280, 800, 100)).anchors.0, 0);
        assert_eq!(again, data);
    }

    #[test]
    fn hud_scale_is_clamped_and_alone_moves_the_hud() {
        assert_eq!(
            Layout::new(1920, 1080, 10),
            Layout::new(1920, 1080, SCALE_MIN)
        );
        assert_eq!(
            Layout::new(1920, 1080, 900),
            Layout::new(1920, 1080, SCALE_MAX)
        );
        assert!(!Layout::new(1920, 1080, 150).is_neutral());
        assert!(!Layout::new(1080, 1920, 50).is_neutral());
        assert_ne!(
            Layout::new(3440, 1440, 100).key(),
            Layout::new(3440, 1440, 120).key()
        );
        assert_eq!(combat_mark(100), 0x4200_0001);
        assert_eq!(f32::from_bits(combat_mark(150) - 1), 32.0 / 1.5);
        assert_eq!(f32::from_bits(combat_mark(50) - 1), 64.0);
    }

    #[test]
    fn a_hud_scale_resizes_the_camera_and_keeps_the_pieces_in_their_corners() {
        let mut camera = record("CAM_HUDCombatCam", &[(0x1b0, 32.0f32.to_bits())]);
        camera[0x169] = 0xc0;
        let mut data = [
            record(
                "goblhealthmeter",
                &[(0x9c, 0xc132_a29c), (0xa0, 7.025f32.to_bits())],
            ),
            record(
                "gohitcounter",
                &[(0x9c, 0x4148_0000), (0xa0, 1.0f32.to_bits())],
            ),
            record(
                "gopb_trianglebg",
                &[(0x9c, 0xbad7_0002), (0xa0, 0x40ec_0000)],
            ),
            camera,
        ]
        .concat();
        let layout = Layout::new(1920, 1080, 150);
        let (dx, dy) = (layout.dx(), layout.dy());
        assert!((dx - (16.0 / 1.5 - 16.0)).abs() < 1e-4, "{dx}");
        assert!((dy + 3.0).abs() < 1e-4, "{dy}");
        let report = apply(&mut data, &layout);
        // Top left: in from both edges by its 16:9 distance, grown with the HUD.
        assert_eq!(
            x_at(&data, "goblhealthmeter", 0x9c),
            f32::from_bits(0xc132_a29c) - dx
        );
        assert_eq!(x_at(&data, "goblhealthmeter", 0xa0), 7.025 + dy);
        // Near the middle, up and down: only sideways.
        assert_eq!(x_at(&data, "gohitcounter", 0x9c), 12.5 + dx);
        assert_eq!(x_at(&data, "gohitcounter", 0xa0), 1.0);
        // Centred near the top: only up and down.
        assert_eq!(
            x_at(&data, "gopb_trianglebg", 0x9c),
            f32::from_bits(0xbad7_0002)
        );
        assert_eq!(x_at(&data, "gopb_trianglebg", 0xa0), 7.375 + dy);
        assert_eq!(get(&data, 3 * 0x700 + 0x1b0), Some(combat_mark(150)));
        assert_eq!(report.anchors.0, 4);
    }

    #[test]
    fn with_a_hud_scale_the_combat_fades_still_cover_the_screen() {
        let full = [
            (-16.0, 9.0, 0.0),
            (16.0, -9.0, 0.0),
            (16.0, 9.0, 0.0),
            (-16.0, -9.0, 0.0),
        ];
        let mut data = [
            quad_mesh("MG_20743d53_0", full),
            quad_mesh("MG_f99c80cd_0", full.map(|(x, y, _)| (x, y, 0.8))),
        ]
        .concat();
        let report = apply(&mut data, &Layout::new(1920, 1080, 50));
        let at = |mesh: usize, field: usize| {
            f32::from_bits(get(&data, mesh * 0xe0 + 0x40 + field).unwrap())
        };
        assert_eq!((at(0, 0), at(0, 4)), (-32.0, 18.0));
        // The pause camera keeps its size: its darkening too.
        assert_eq!((at(1, 0), at(1, 4)), (-16.0, 9.0));
        assert_eq!(report.quads.0, 2);
    }

    #[test]
    fn a_centred_hud_stays_in_the_16_9_middle_but_the_fades_still_cover_the_frame() {
        let full = [
            (-16.0, 9.0, 0.0),
            (16.0, -9.0, 0.0),
            (16.0, 9.0, 0.0),
            (-16.0, -9.0, 0.0),
        ];
        let mut data = [
            record(
                "goblhealthmeter",
                &[(0x9c, 0xc132_a29c), (0xa0, 7.0f32.to_bits())],
            ),
            quad_mesh("MG_20743d53_0", full),
        ]
        .concat();
        let layout = Layout::new(5120, 1440, 100).centred(true);
        assert!(!layout.is_neutral());
        assert_ne!(layout.key(), Layout::new(5120, 1440, 100).key());
        apply(&mut data, &layout);
        // The meter keeps the game's place, inside the 16:9 middle of the wider camera.
        assert_eq!(
            x_at(&data, "goblhealthmeter", 0x9c),
            f32::from_bits(0xc132_a29c)
        );
        // The combat fade still spans the whole 32:9 frame (k 2).
        assert_eq!(f32::from_bits(get(&data, 0x700 + 0x40).unwrap()), -32.0);
        // With a HUD scale the pieces only follow the scale, as at 16:9.
        let scaled = Layout::new(5120, 1440, 50).centred(true);
        assert!((scaled.anchor_dx() - Layout::new(1920, 1080, 50).dx()).abs() < 1e-4);
    }
}
