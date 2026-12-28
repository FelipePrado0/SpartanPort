//! New Game+ in the title screen's own menu: after a difficulty already finished is confirmed, a
//! second page of the difficulty screen asks how to start (`src/new_game_hook.h` does the rest).
//!
//! The title menu is the `SMI_Shell` script of `SHELL.WAD`, in the format of `pause_menu`. The page
//! is a state of its own after NewGameMenu, with three rows as children, drawn with the difficulty
//! screen's rows and texts. The four difficulties go to it instead of to the intro; it goes on to
//! the intro at once when the difficulty was never finished or the port cannot do New Game+.

use super::pause_menu::{
    ancestors, be, call, decode, first_block, le32, pool_end, push, put, put_le32, repad, script,
    signed32, splice, transition, trigger_words, Appended, MenuError, Script,
};

const UP: [usize; 2] = [0xe0, 0xec];
const DOWN: [usize; 2] = [0xe4, 0xf0];
const CONFIRM: [usize; 1] = [0xe9];
const BACK: [usize; 1] = [0xeb];
const ROWS: usize = 3;
/// The page's record without its rows, one row's, and all of it.
const PAGE_SIZE: usize = 28;
const ROW_SIZE: usize = 52;
const SIZE: usize = PAGE_SIZE + ROWS * ROW_SIZE;
/// Builtins (`src/probe.c` `menu_setting`): whether the port can do New Game+, then the kinds of
/// start of `src/new_game_hook.h`, by number.
const AVAILABLE: usize = 0xf56;
const CHOOSE: usize = 0xf57;
/// The two letters of the language file the game opened, as a number.
const LANGUAGE: usize = 0xf5a;
/// The kind each row starts: everything unlocked, from scratch, a normal new game.
const KINDS: [usize; ROWS] = [2, 1, 0];
/// The difficulty screen's text variables, one a row.
const FIRST_ROW: usize = 0x142;
const POP: u8 = 0x43;
const END: u8 = 0x49;

/// The rows in English, for the languages without their own below.
const ENGLISH: [&str; ROWS] = [
    "New Game+ with all weapons and upgrades",
    "New Game+ from scratch",
    "Normal new game",
];
/// By the letters of the game's own language file (`R_LANG_FR.WAD`). The game picks the file, not the
/// launcher's setting, so the page asks which one it opened (`LANGUAGE`). Only with characters that
/// file's text has: its font has no others.
const TRANSLATED: [(&[u8; 2], [&str; ROWS]); 14] = [
    (
        b"FR",
        [
            "Nouvelle partie+ avec tout l'équipement",
            "Nouvelle partie+ depuis zéro",
            "Nouvelle partie normale",
        ],
    ),
    (
        b"DE",
        [
            "Neues Spiel+ mit der ganzen Ausrüstung",
            "Neues Spiel+ von Grund auf",
            "Normales neues Spiel",
        ],
    ),
    (
        b"ES",
        [
            "Nueva partida+ con todas las armas y mejoras",
            "Nueva partida+ desde cero",
            "Nueva partida normal",
        ],
    ),
    (
        b"LA",
        [
            "Nueva partida+ con todas las armas y mejoras",
            "Nueva partida+ desde cero",
            "Nueva partida normal",
        ],
    ),
    (
        b"IT",
        [
            "Nuova partita+ con tutto l'equipaggiamento",
            "Nuova partita+ da zero",
            "Nuova partita normale",
        ],
    ),
    (
        b"NL",
        [
            "Nieuw spel+ met alle wapens en upgrades",
            "Nieuw spel+ vanaf nul",
            "Normaal nieuw spel",
        ],
    ),
    (
        b"PT",
        [
            "Novo Jogo+ com todas as armas e melhorias",
            "Novo Jogo+ do zero",
            "Novo jogo normal",
        ],
    ),
    (
        b"BR",
        [
            "Novo Jogo+ com todas as armas e melhorias",
            "Novo Jogo+ do zero",
            "Novo jogo normal",
        ],
    ),
    (
        b"RU",
        [
            "Новая игра+ со всем оружием и улучшениями",
            "Новая игра+ с нуля",
            "Обычная новая игра",
        ],
    ),
    (
        b"PL",
        [
            "Nowa gra+ z całym wyposażeniem",
            "Nowa gra+ od zera",
            "Zwykła nowa gra",
        ],
    ),
    (
        b"TR",
        [
            "Tüm silahlar ve geliştirmelerle Yeni Oyun+",
            "Sıfırdan Yeni Oyun+",
            "Normal yeni oyun",
        ],
    ),
    (
        b"JA",
        [
            "すべての武器と強化でニューゲーム+",
            "最初からニューゲーム+",
            "通常のニューゲーム",
        ],
    ),
    (
        b"KO",
        [
            "모든 무기와 강화로 새 게임+",
            "처음부터 새 게임+",
            "일반 새 게임",
        ],
    ),
    (
        b"ZH",
        [
            "保留所有武器和升級的新遊戲+",
            "從零開始的新遊戲+",
            "普通新遊戲",
        ],
    ),
];

fn int(value: usize) -> Result<Vec<u8>, MenuError> {
    Ok([&[0x01][..], &be(value, 4)?].concat())
}

fn go(state: usize) -> Result<Vec<u8>, MenuError> {
    Ok([&[0x47][..], &be(state, 4)?].concat())
}

/// Sets the script's text variable `local` to the literal that `text` pushes.
fn assign(text: &[u8], local: usize) -> Result<Vec<u8>, MenuError> {
    Ok([text, &[0x09], &be(0xe000 | local, 2)?, &[POP]].concat())
}

/// The `SHELL.WAD` in `data` with the page; an error when its menu is not the one expected or
/// already has the page.
pub fn patch(data: &[u8]) -> Result<Vec<u8>, MenuError> {
    let s = Script::parse_named(data, "SMI_Shell")?;
    let (base, first) = (s.base, s.base + s.lit);
    let menu = s.one("NewGameMenu")?.clone();
    let intro = s.one("PlayIntroMpeg")?.clone();
    let row_name = s.one("difficultyEasy")?.id;
    let insert = menu.at + menu.size;
    let relocated = |state: usize| state + if state + 4 >= insert { SIZE } else { 0 };
    let (page, menu_ref, intro_ref) = (insert - 4, menu.at - 4, intro.at - 4);
    let row = |i: usize| page + PAGE_SIZE + i * ROW_SIZE;

    let mut append = Appended {
        start: pool_end(&s)?,
        bytes: Vec::new(),
    };
    // The last literal is the first level's name, which the game reads together with the zeros after
    // it: with other text there instead, the level never loads.
    append.add(&[0; 64]);
    let mut rows_in = |texts: [&str; ROWS]| -> Result<Vec<u8>, MenuError> {
        let mut code = Vec::new();
        for (i, text) in texts.iter().enumerate() {
            code.extend(assign(&append.text(text.as_bytes())?, FIRST_ROW + i)?);
        }
        Ok(code)
    };
    let mut texts = rows_in(ENGLISH)?;
    for (file, translated) in TRANSLATED {
        let rows = rows_in(translated)?;
        texts.extend([vec![0x13], be(LANGUAGE, 2)?].concat());
        texts.extend(int(usize::from(file[0]) << 8 | usize::from(file[1]))?);
        texts.extend([vec![0x3f, 0x17], be(rows.len(), 2)?, rows].concat());
    }
    let literal = |text: &[u8]| push(s.literal(text)?);

    // How the difficulty screen opens: the help of its buttons, a call and the title's group, then its rows.
    let entry = first_block(&menu, 1)?;
    let ops = decode(
        data,
        first + entry,
        first + entry + s.block_bytes(entry)?.len(),
    )?;
    let opens = ops.iter().position(|op| op.opcode == 0x4a);
    let rows = ops.iter().position(|op| op.opcode == 0x0c);
    let (Some(3), Some(rows)) = (opens, rows) else {
        return Err(script("the difficulty screen does not open as expected"));
    };
    let (from, to) = (ops[3].offset, ops[rows - 1].offset);
    let fade = ops[3].offset as i64 - first as i64 + 5 + signed32(ops[3].operand);
    let shows = &data[from + 5..to];

    // The page: with nothing to ask, on to the intro. A jump counts from its end.
    let at = append.here();
    let start = [
        vec![0x13],
        be(CHOOSE, 2)?,
        vec![POP],
        go(relocated(intro_ref))?,
        vec![END],
    ]
    .concat();
    let mut ask = data[first + entry..from].to_vec();
    // The three checks below are 15 bytes with their jumps.
    const CHECKS: usize = 6 + 11;
    ask.extend(call(fade, at + CHECKS + ask.len())?);
    ask.extend_from_slice(shows);
    ask.extend(texts);
    ask.extend(assign(&literal(b"")?, FIRST_ROW + ROWS)?);
    for i in 0..=ROWS {
        ask.extend(clip(&s, 0, &format!("menuItem{i}Enable"), 1.0)?);
    }
    ask.extend(go(row(0))?);
    ask.push(END);
    let checks = [
        vec![0x13],
        be(AVAILABLE, 2)?,
        vec![0x17],
        be(11 + ask.len(), 2)?,
        // The difficulty just chosen was finished before.
        vec![0x03, 0x00, 0xc4, 0x0c, 0x00, 0xed, 0x19, 0x41, 0x17],
        be(ask.len(), 2)?,
    ]
    .concat();
    if checks.len() != CHECKS {
        return Err(script("New Game+ page size mismatch"));
    }
    append.add(&[checks, ask, start].concat());
    let page_entry = at;

    let sound = |record: &str, triggers: &[usize]| -> Result<i64, MenuError> {
        let code = transition(s.one(record)?, triggers)?;
        let op = decode(data, first + code, first + code + 5)?[0];
        if op.opcode != 0x4a {
            return Err(script(format!("{record} plays no sound as expected")));
        }
        Ok(code as i64 + 5 + signed32(op.operand))
    };
    let (moved, back) = (sound("difficultyEasy", &UP)?, sound("NewGameMenu", &BACK)?);
    let confirmed = sound("NewGame", &CONFIRM)?;
    let event = |sound: i64, middle: &[u8], state: usize, at: usize| {
        Ok::<_, MenuError>([&call(sound, at)?, middle, &go(state)?, &[END]].concat())
    };
    let page_back = append.here();
    append.add(&event(back, &[], menu_ref, page_back)?);

    let item = |kind: usize, code: usize| be(kind << 24 | code, 4);
    let mut record = [
        be(0x0400_0000 | SIZE, 4)?,
        be(menu.parent, 4)?,
        be(menu.id, 4)?,
        item(1, page_entry)?,
        item(2, first_block(&menu, 2)?)?, // the difficulty screen's own way out
        item(3, page_back)?,
        trigger_words(&BACK)?,
    ]
    .concat();
    for (i, kind) in KINDS.into_iter().enumerate() {
        let select = format!("menuItem{i}Select");
        let enter = append.add(&[clip(&s, 8, &select, 0.0)?, vec![END]].concat());
        let leave = append.add(&[clip(&s, 9, &select, 0.0)?, vec![END]].concat());
        let at = append.here();
        let up = append.add(&event(moved, &[], row((i + ROWS - 1) % ROWS), at)?);
        let at = append.here();
        let down = append.add(&event(moved, &[], row((i + 1) % ROWS), at)?);
        let mut choose = Vec::new();
        if kind == 0 {
            // A normal new game: Kratos' own looks, which change nothing.
            choose.extend([int(0)?, vec![0x07, 0x00, 0xe8, POP]].concat());
        }
        choose.extend([vec![0x13], be(CHOOSE + kind, 2)?, vec![POP]].concat());
        let at = append.here();
        let confirm = append.add(&event(confirmed, &choose, relocated(intro_ref), at)?);
        record.extend(
            [
                be(0x0400_0000 | ROW_SIZE, 4)?,
                be(page, 4)?,
                be(row_name, 4)?,
                item(1, enter)?,
                item(2, leave)?,
                item(3, up)?,
                trigger_words(&UP)?,
                item(3, down)?,
                trigger_words(&DOWN)?,
                item(3, confirm)?,
                trigger_words(&CONFIRM)?,
            ]
            .concat(),
        );
    }
    if record.len() != SIZE {
        return Err(script("New Game+ page size mismatch"));
    }

    // The symbol table that follows stays aligned.
    append.add(&vec![
        0;
        append.bytes.len().next_multiple_of(4)
            - append.bytes.len()
    ]);

    // The states after the page move; the difficulties go to it.
    let mut edits = Vec::new();
    for (a, b) in s.spans()? {
        for op in decode(data, first + a, first + b)? {
            if op.opcode == 0x47 {
                edits.push((op.offset + 1, be(relocated(op.operand as usize), 4)?));
            }
        }
    }
    for name in [
        "difficultyEasy",
        "difficultyNormal",
        "difficultyHard",
        "difficultyVeryHard",
    ] {
        let code = transition(s.one(name)?, &CONFIRM)?;
        let end = first + code + s.block_bytes(code)?.len();
        let found: Vec<usize> = decode(data, first + code, end)?
            .iter()
            .filter(|op| op.opcode == 0x47 && op.operand as usize == intro_ref)
            .map(|op| op.offset + 1)
            .collect();
        let [at] = found[..] else {
            return Err(script(format!(
                "{name} does not start the game as expected"
            )));
        };
        edits.push((at, be(page, 4)?));
    }
    let above = s
        .records
        .iter()
        .find(|r| r.at - 4 == menu.parent)
        .ok_or_else(|| script("NewGameMenu has no parent"))?;
    for up in ancestors(&s, above)? {
        edits.push((base + up.at, be(0x0400_0000 | (up.size + SIZE), 4)?));
    }
    for r in &s.records {
        if r.parent + 4 >= insert && r.parent < s.code {
            edits.push((base + r.at + 4, be(relocated(r.parent), 4)?));
        }
    }

    let mut out = data.to_vec();
    for (at, value) in edits {
        put(&mut out, at, &value)?;
    }
    let old = le32(data, base - 0x40 + 4)?;
    splice(&mut out, base + s.symtab, base + s.symtab, &append.bytes);
    splice(&mut out, base + insert, base + insert, &record);
    let grown = SIZE + append.bytes.len();
    for (offset, delta) in [(0x08, grown), (0x0c, SIZE), (0x10, grown)] {
        let value = le32(data, base + offset)? + delta;
        put_le32(&mut out, base + offset, value)?;
    }
    put_le32(&mut out, base - 0x40 + 4, old + grown)?;
    repad(&mut out, base + old + grown, old, old + grown);
    Ok(out)
}

/// Plays `name` of the difficulty screen's rows on `layer`, from `from` as the game does.
fn clip(s: &Script, layer: usize, name: &str, from: f32) -> Result<Vec<u8>, MenuError> {
    let float = |value: f32| [&[0x00][..], &value.to_bits().to_be_bytes()].concat();
    Ok([
        push(s.literal(b"UIDifficultySubmenuAG")?)?,
        int(layer)?,
        push(s.literal(name.as_bytes())?)?,
        float(1.0),
        float(from),
        int(5)?,
        vec![0x13, 0x00, 0x5a, POP],
    ]
    .concat())
}
