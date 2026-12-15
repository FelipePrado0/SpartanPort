//! The release notes the launcher shows once after an update (spec 3.3.0 Parte 4 item 8).

use std::io::Read;
use std::time::Duration;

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

const TAG_API: &str = "https://api.github.com/repos/FelipePrado0/SpartanPort/releases/tags/";
const BODY_LIMIT: u64 = 256 * 1024;
const IMAGE_LIMIT: u64 = 8 * 1024 * 1024;
/// Widest an image is kept: the dialog is narrower than this, and a screenshot is much wider.
const IMAGE_WIDTH: u32 = 1000;

/// The tag GitHub holds the release of `version` under, on this system.
pub fn tag(version: &str) -> String {
    let system = if cfg!(windows) { "windows" } else { "linux" };
    format!("{system}-v{version}")
}

/// The text of a published release out of GitHub's answer; None for a draft or an empty text.
pub fn body_of(json: &str) -> Option<String> {
    let value: serde_json::Value = serde_json::from_str(json).ok()?;
    if value.get("draft")?.as_bool()? {
        return None;
    }
    let body = value.get("body")?.as_str()?.trim();
    (!body.is_empty()).then(|| body.to_string())
}

/// The release text of `version`, or None on any failure (the short notes above then show).
pub fn fetch_body(version: &str) -> Option<String> {
    let url = format!("{TAG_API}{}", tag(version));
    let (reader, _) = crate::core::update::get(
        &url,
        Some("application/vnd.github+json"),
        Some(Duration::from_secs(5)),
    )
    .ok()?;
    let mut json = String::new();
    reader.take(BODY_LIMIT).read_to_string(&mut json).ok()?;
    body_of(&json)
}

/// Only pictures GitHub hosts: the release text is public and must not make the launcher call
/// anywhere else.
pub fn image_allowed(url: &str) -> bool {
    let Some(rest) = url.strip_prefix("https://") else {
        return false;
    };
    let host = rest.split(['/', '?', '#']).next().unwrap_or("");
    !host.contains('@')
        && (host == "github.com"
            || host == "raw.githubusercontent.com"
            || host.ends_with(".githubusercontent.com"))
}

/// A picture as PNG bytes no wider than the dialog can show; None when it cannot be fetched or
/// decoded.
pub fn fetch_image(url: &str) -> Option<Vec<u8>> {
    if !image_allowed(url) {
        return None;
    }
    let (reader, _) = crate::core::update::get(url, None, Some(Duration::from_secs(10))).ok()?;
    let mut bytes = Vec::new();
    reader.take(IMAGE_LIMIT).read_to_end(&mut bytes).ok()?;
    shrink(&bytes)
}

fn shrink(bytes: &[u8]) -> Option<Vec<u8>> {
    let mut picture = ::image::load_from_memory(bytes).ok()?;
    if picture.width() > IMAGE_WIDTH {
        let height = (u64::from(picture.height()) * u64::from(IMAGE_WIDTH)
            / u64::from(picture.width()))
        .max(1) as u32;
        picture =
            picture.resize_exact(IMAGE_WIDTH, height, ::image::imageops::FilterType::Triangle);
    }
    let mut png = Vec::new();
    picture
        .write_to(
            &mut std::io::Cursor::new(&mut png),
            ::image::ImageFormat::Png,
        )
        .ok()?;
    Some(png)
}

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

#[cfg(test)]
#[allow(clippy::unwrap_used, clippy::expect_used)]
mod tests {
    use super::*;

    #[test]
    fn a_draft_or_empty_release_has_no_text() {
        assert_eq!(
            body_of(r##"{"draft":false,"body":"  # Hi \n"}"##).as_deref(),
            Some("# Hi")
        );
        assert!(body_of(r##"{"draft":true,"body":"# Hi"}"##).is_none());
        assert!(body_of(r#"{"draft":false,"body":"   "}"#).is_none());
        assert!(body_of(r#"{"draft":false,"body":null}"#).is_none());
        assert!(body_of("not json").is_none());
    }

    #[test]
    fn only_github_pictures_are_fetched() {
        for ok in [
            "https://github.com/FelipePrado0/SpartanPort/releases/download/windows-v3.3.0/a.jpg",
            "https://raw.githubusercontent.com/x/y/main/a.png",
            "https://user-images.githubusercontent.com/1/a.png",
        ] {
            assert!(image_allowed(ok), "{ok}");
        }
        for bad in [
            "http://github.com/a.png",
            "https://example.com/a.png",
            "https://github.com.evil.com/a.png",
            "https://github.com@evil.com/a.png",
            "https://evilgithubusercontent.com/a.png",
            "file:///C:/a.png",
        ] {
            assert!(!image_allowed(bad), "{bad}");
        }
    }

    #[test]
    fn a_wide_picture_is_shrunk_and_a_jpeg_is_read() {
        let mut wide = ::image::RgbImage::new(3440, 1440);
        for (x, y, p) in wide.enumerate_pixels_mut() {
            *p = ::image::Rgb([(x % 256) as u8, (y % 256) as u8, 40]);
        }
        let mut jpeg = Vec::new();
        wide.write_to(
            &mut std::io::Cursor::new(&mut jpeg),
            ::image::ImageFormat::Jpeg,
        )
        .unwrap();
        let png = shrink(&jpeg).expect("a JPEG");
        let small = ::image::load_from_memory(&png).unwrap();
        assert_eq!((small.width(), small.height()), (1000, 418));
        assert!(shrink(b"not a picture").is_none());
    }

    /// Reaches GitHub: `cargo test -- --ignored published_release`.
    #[test]
    #[ignore = "needs the network"]
    fn the_published_release_text_and_a_picture_come_from_github() {
        let body = fetch_body("3.2.1").expect("the 3.2.1 release text");
        assert!(body.len() > 1000, "{} bytes", body.len());
        let png = fetch_image(
            "https://raw.githubusercontent.com/FelipePrado0/SpartanPort/main/launcher-rust/assets/spartanport-logo.png",
        )
        .expect("a picture");
        assert!(::image::load_from_memory(&png).is_ok());
        assert!(
            fetch_body("0.0.0").is_none(),
            "a release that does not exist"
        );
    }

    #[test]
    fn the_tag_names_the_system() {
        let tag = tag("3.3.0");
        assert!(tag == "windows-v3.3.0" || tag == "linux-v3.3.0", "{tag}");
    }
}
