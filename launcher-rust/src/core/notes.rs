//! The release notes the launcher shows once after an update (spec 3.3.0 Parte 4 item 8).

/// The `settings.json` key holding the version whose notes were shown.
pub const SEEN_KEY: &str = "notes_seen";

const EN: &str = "\
- Field of view changes live while you play (overlay, pause menu, or hold F9 and press Up/Down); \
the title screen keeps the game's own view.
- F7 really hides the combat HUD.
- On wide screens the HUD and the button prompts sit at the screen's corners, or in the 16:9 \
middle if you prefer; HUD size from 50 to 150%.
- Pause, menus and the title screen are darkened across the whole wide screen.
- The overlay shows your CPU and GPU; the logs say more about your PC and settings.
- A tidier launcher: new tabs, shorter texts, Discord and GitHub buttons.
- Warnings before playing when something looks wrong; they never block the game.
- Support: report a bug in one click and a short FAQ. Nothing is ever sent on its own.";

const PT: &str = "\
- O campo de visão muda ao vivo enquanto você joga (overlay, menu de pausa, ou segure F9 e aperte \
Cima/Baixo); a tela título mantém a visão do jogo.
- O F7 esconde de verdade o HUD de combate.
- Em telas largas o HUD e os botões de ação ficam nos cantos da tela, ou no meio 16:9 se preferir; \
tamanho do HUD de 50 a 150%.
- Pausa, menus e tela título escurecem a tela larga inteira.
- O overlay mostra sua CPU e GPU; os logs dizem mais sobre o seu PC e as configurações.
- Launcher mais organizado: abas novas, textos mais curtos, botões do Discord e do GitHub.
- Avisos antes de jogar quando algo parece errado; eles nunca bloqueiam o jogo.
- Suporte: relatório de bug em um clique e uma FAQ curta. Nada é enviado sozinho.";

/// The notes in `lang`: Portuguese, else English (the other languages read the English ones).
pub fn text(lang: &str) -> &'static str {
    if lang == "pt" {
        PT
    } else {
        EN
    }
}

/// Whether the notes of `version` are due: an install that already had settings and has not seen
/// them (a new install goes through the setup instead).
pub fn due(had_settings: bool, seen: Option<&str>, version: &str) -> bool {
    had_settings && seen != Some(version)
}
