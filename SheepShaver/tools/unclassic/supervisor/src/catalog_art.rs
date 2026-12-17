//! Original Finder glyphs for the built-ins and curated Flathub entries.
//! Keep the same identity before installation, after installation and on the Desktop.

pub fn glyph(id: &str) -> Option<&'static str> {
    Some(match id {
        "firefox" => {
            "
.....kkkkkk.....
...kkwhhhhhkk...
..kwssggssssbk..
.kwsgggggssbbbk.
.kwsgggsssssbbk.
kwsbggsssssbbbk.
kssbbsggssggbbkk
ksbbbggggggbbkyk
kbbbbggggbbbkyok
.kbbbgggbbkkyok.
.kbbbbgbkkyookk.
..kbbbkkyoobk...
.kkkkyyoobkk....
kyyyookkkk......
kookk...........
.kk............."
        }
        "geany" => {
            "
................
kkkkkkkkkkkkkkk.
kwwwwwwwwwwwwwkk
kwkssssssssssbkk
kwbbbbbbbbbbbakk
kwwwwwwwwwwwwkkk
kwwwwbwwrwwgwwkk
kwwwbwwrwwwwgwkk
kwwbwwwrwwwwwgkk
kwwwbwrwwwwwgwkk
kwwwwbrwwwwgwwkk
kwwwwrwwwwwwwwkk
kwwwwwwwwwwwwkkk
kkkkkkkkkkkkkkkk
.kkkkkkkkkkkkkk.
................"
        }
        "org.gnome.calculator" => {
            "
..kkkkkkkkkkk...
.kw1111111112k..
.k1kkkkkkkkk2kk.
.k1klllgkgkk2kk.
.k1klllgkgkk2kk.
.k1kkkkkkkkk2kk.
.k11111111112kk.
.k1ww1ww1ww12kk.
.k13313313312kk.
.k1ww1ww1yy12kk.
.k1331331oo12kk.
.k1ww1ww1oo12kk.
.k1331331rr12kk.
.k22222222222kk.
..kkkkkkkkkkkkk.
...kkkkkkkkkkk.."
        }
        "org.gnome.texteditor" => {
            "
.kkkkkkkkk......
.kwwwwwww1k.....
.kwwwwwww11k....
.kw33333wkkk.kk.
.kwwwwwwwwwkkyok
.kw333333wkkyork
.kwwwwwwwkkyork.
.kw33333kkyorkk.
.kwwwwwkkyorkkk.
.kw333kkyorkwkk.
.kwwwkkhorkwwkk.
.kwwkkhhkkwwwkk.
.kwwkkkkwwwwwkk.
.k11111111111kk.
.kkkkkkkkkkkkkk.
..kkkkkkkkkkkk.."
        }
        "org.gimp.gimp" => {
            "
................
.....kkkkkk...kk
...kkwwhhhkk.kyk
..kwrrhhyyhkkyok
.kwrrhhyyhkkyok.
.kwhhhhhkkyokk..
kwggghhhkkyokhk.
kwgghhhkkhokhhkk
kwhhhhkk23khh2kk
kwhbbk223khh2kk.
.kbbbk33khh2kk..
.khhkkkhhh2kk...
..k2kkhh2kk.....
...kkkkkk.......
................
................"
        }
        "io.github.celluloid_player.celluloid" => {
            "
................
................
kkkkkkkkkkkkkkk.
kwkwkwkwkwkwkwkk
kkkkkkkkkkkkkkkk
kssskbbbbbbbaakk
kssskykbbbbbaakk
kssskyykbbbaaakk
kssskyyyykbaaakk
ksbbkyykbbaaaakk
kbbbkykbbaaaaakk
kbbbkbaaaaaaaakk
kkkkkkkkkkkkkkkk
kwkwkwkwkwkwkwkk
kkkkkkkkkkkkkkk.
................"
        }
        "org.libreoffice.libreoffice" => {
            "
....kkkkkkkkk...
....kwwwwwwwwk..
..kkkkkkkkkw1kk.
..kwwwwwwwwk1kk.
kkkkkkkkk1wk1kk.
kwwwwwww1kwk1kk.
kwbbbbbw11kk1kk.
kwwwwwwwkkkklkk.
kw333333wwkkgkk.
kwwwwwwwwwkkgkk.
kw333333wwkkkkk.
kwwwwwwwwwkkk...
kwbbbbbbbbkkk...
kwsssssssskkk...
kkkkkkkkkkk.....
.kkkkkkkkkk....."
        }
        _ => return None,
    })
}

// Use the four orthogonal neighbours to round exterior corners at Finder size.
// Repeated marks and hard edges stay sharp instead of picking up blended colors.
pub fn pixels(glyph: &str, large: bool) -> Vec<u8> {
    let grid = glyph.trim().as_bytes();
    let at = |x: usize, y: usize| grid[17 * y + x];
    let mut rgba = Vec::new();
    let n: usize = if large { 32 } else { 16 };
    for j in 0..n {
        for i in 0..n {
            let color = if large {
                let (x, y) = (i / 2, j / 2);
                let a = at(x, y.saturating_sub(1));
                let b = at(x.saturating_sub(1), y);
                let c = at((x + 1).min(15), y);
                let d = at(x, (y + 1).min(15));
                let h = if i % 2 == 0 { b } else { c };
                let v = if j % 2 == 0 { a } else { d };
                if a != d && b != c && h == v {
                    h
                } else {
                    at(x, y)
                }
            } else {
                at(i, j)
            };
            let rgb = match color {
                b'.' => {
                    rgba.extend([0, 0, 0, 0]);
                    continue;
                }
                b'k' => [34, 34, 34],
                b'w' => [255, 255, 255],
                b'1' => [221, 221, 221],
                b'2' => [170, 170, 170],
                b'3' => [85, 85, 85],
                b'h' => [255, 255, 204],
                b'y' => [255, 204, 102],
                b'o' => [204, 153, 102],
                b'r' => [204, 102, 102],
                b's' => [153, 204, 204],
                b'b' => [102, 153, 204],
                b'a' => [51, 102, 153],
                b'g' => [102, 153, 102],
                b'l' => [204, 255, 204],
                _ => unreachable!("invalid glyph"),
            };
            rgba.extend(rgb);
            rgba.push(255);
        }
    }
    rgba
}
