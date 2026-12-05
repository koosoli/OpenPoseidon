//! The game-export part of Grove Studio's headless CLI (`src/agent.rs` `headless`), same options and checks.
//! Only `--lod game` (a Poseidon .p3d with the game LOD ladder) and its `--inspect` are kept.
use crate::tree::{self, Settings};
use serde_json::json;
use std::path::{Path, PathBuf};

/// The Grove Studio revision this generator's output matches (GROVE-INGAME-GEN cache key, part 1).
pub const GENERATOR: &str = "grove-studio 27a48bc + claude/grove-look7 14f0fc6 f3213bc 90853f1 0492481 + claude/grove-all 8d45ba8 f139378 a80c2a2 + claude/branch-wind 25bd3a7";

pub const HELP: &str = "grove-gen: Grove Studio's game export, headless

  grove-gen --headless --preset NAME [--species-file FILE] [--seed N] [--height M] [--maturity X] [--density X]
            [--season summer|autumn|spring|winter] --lod game [--prefix PREFIX] [--budgets N,N,N,N]
            [--twig-cards [--near-leaves N] [--card-bend X]] [--opaque-leaves] [--forest-proxy] [--no-trim-cards]
            [--count N] --out FILE.p3d
  grove-gen ... --lod game --inspect   (triangle counts per level as JSON)
  grove-gen --headless --preset grove-reed [--species-file REED.species] [--seed N] [--height M] --lod game
            [--prefix PREFIX] [--budgets NEAR,MID] --out FILE.p3d   (a common-reed clump, GROVE-REEDS)";

/// `--card-bend 0..1`: share of the crown ellipsoid in the twig cards' normals.
fn card_bend(args: &[String]) -> Result<Option<f32>, String> {
    option(args, "--card-bend").map(|v| v.parse::<f32>().map_err(|_| "Invalid --card-bend".to_string())).transpose()
}

pub fn option(args: &[String], key: &str) -> Option<String> {
    args.windows(2).find(|a| a[0] == key).map(|a| a[1].clone())
}

pub fn headless(args: &[String]) -> Result<(), String> {
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--headless" | "--inspect" | "--forest-proxy" | "--opaque-leaves" | "--twig-cards" | "--no-trim-cards" | "--spray-level" | "--leaf-thickness" | "--baked-vis" => i += 1,
            "--bark-weathering" | "--bark-color" | "--bark-height" | "--bark-normal" | "--leaf-atlas" | "--preset" | "--seed"
            | "--height" | "--maturity" | "--density" | "--format" | "--lod" | "--count" | "--prefix" | "--species-file"
            | "--budgets" | "--card-bend" | "--near-leaves" | "--baked-vis-k" | "--spray-budgets" | "--config" | "--out" | "--season" | "--parallax-depth" => {
                if i + 1 == args.len() || args[i + 1].starts_with("--") {
                    return Err(format!("Missing value for {}", args[i]));
                }
                i += 2
            }
            other => return Err(format!("Unknown option: {other}")),
        }
    }
    // GROVE-REEDS: a reed bed is not a Solstice tree; its own generator takes the same command line
    if option(args, "--preset").as_deref() == Some(crate::reed::PRESET) {
        return crate::reed::headless(args);
    }
    if let Some(file) = option(args, "--species-file") {
        // The species text replaces the preset's own definition; the preset names its bark.
        let id = option(args, "--preset").ok_or("--species-file needs --preset (its base species)")?;
        let text = std::fs::read_to_string(&file).map_err(|e| format!("{file}: {e}"))?;
        crate::reference::override_species(&id.to_lowercase(), text)?;
    }
    let mut s = if let Some(path) = option(args, "--config") {
        tree::load_project(Path::new(&path))?
    } else {
        Settings::preset(&option(args, "--preset").unwrap_or_else(|| "solstice-oak".into()))?
    };
    if let Some(v) = option(args, "--seed") {
        s.seed = v.parse().map_err(|_| "Invalid seed")?
    }
    if let Some(v) = option(args, "--height") {
        s.height = v.parse().map_err(|_| "Invalid height")?
    }
    if let Some(v) = option(args, "--maturity") {
        s.maturity = v.parse().map_err(|_| "Invalid maturity")?
    }
    if let Some(v) = option(args, "--density") {
        s.density = v.parse().map_err(|_| "Invalid density")?
    }
    if let Some(v) = option(args, "--season") {
        s.season = match v.as_str() {
            "summer" | "0" => 0,
            "autumn" | "1" => 1,
            "spring" | "2" => 2,
            "winter" | "3" => 3,
            _ => return Err("Season must be summer, autumn, spring or winter".into()),
        };
    }
    if let Some(v) = option(args, "--parallax-depth") {
        s.parallax_depth = v.parse().map_err(|_| "Invalid parallax depth")?;
    }
    if let Some(v) = option(args, "--bark-weathering") { s.bark_weathering = v.parse().map_err(|_| "Invalid bark weathering")?; }
    if let Some(v) = option(args, "--bark-color") { s.bark_color_path = Some(v); }
    if let Some(v) = option(args, "--bark-height") { s.bark_height_path = Some(v); }
    if let Some(v) = option(args, "--bark-normal") { s.bark_normal_path = Some(v); }
    if let Some(v) = option(args, "--leaf-atlas") { s.leaf_atlas_path = Some(v); }
    s.validate()?;

    if option(args, "--lod").as_deref() != Some("game") {
        return Err("grove-gen writes the game ladder only: pass --lod game".into());
    }
    let opaque_leaves = args.iter().any(|a| a == "--opaque-leaves");
    let twig_cards = args.iter().any(|a| a == "--twig-cards");
    if twig_cards && opaque_leaves {
        return Err("--twig-cards needs --lod game and excludes --opaque-leaves".into());
    }
    let budgets = match option(args, "--budgets") {
        Some(v) => Some(
            v.split(',')
                .map(|n| n.trim().parse::<usize>().map_err(|_| "Invalid --budgets"))
                .collect::<Result<Vec<_>, _>>()?,
        ),
        None => None,
    };
    let trim = !args.iter().any(|a| a == "--no-trim-cards");
    // GROVE-FROM-MEGAPLANTS S2: one plate per flat leaf spray at mid and far (default off)
    let mut spray_level = args.iter().any(|a| a == "--spray-level").then_some(crate::twigs::SPRAY_BUDGETS);
    // GROVE-BAKED-VIS step A: `--spray-budgets MID,FAR` (P3D faces) replaces SPRAY_BUDGETS (the far level is the lever)
    if let (Some(b), Some(v)) = (spray_level.as_mut(), option(args, "--spray-budgets")) {
        let n: Vec<usize> = v.split(',').map(|x| x.trim().parse::<usize>()).collect::<Result<_, _>>()
            .map_err(|_| "Invalid --spray-budgets")?;
        if n.len() != 2 { return Err("--spray-budgets takes MID,FAR".into()); }
        *b = [n[0], n[1]];
    }
    if spray_level.is_some() && !twig_cards {
        return Err("--spray-level needs --twig-cards".into());
    }
    if args.iter().any(|a| a == "--inspect") {
        let mut ladder = if twig_cards {
            crate::twigs::ladder_with_sprays(&s, budgets.as_deref(), trim, card_bend(args)?.unwrap_or(crate::twigs::DEFAULT_BEND), spray_level)?
        } else if opaque_leaves {
            crate::gamelod::ladder_with(&s, &crate::gamelod::opaque_rungs(budgets.as_deref())?)
        } else {
            match &budgets {
                Some(b) => crate::gamelod::ladder_with(&s, &crate::gamelod::rungs_with_budgets(b)?),
                None => crate::gamelod::ladder(&s),
            }
        };
        if trim { crate::gamelod::trim_cards(&mut ladder); }
        let twigs = ladder.twig.as_ref().map(|t| json!(t.report));
        println!("{}", json!({"settings":s,"levels":crate::gamelod::stats(&ladder),"twigCards":twigs}));
        return Ok(());
    }
    let out = PathBuf::from(option(args, "--out").unwrap_or_else(|| "exports/tree.p3d".into()));
    let format = option(args, "--format").unwrap_or_else(|| "p3d".into());
    if format != "p3d" || out.extension().and_then(|x| x.to_str()) != Some("p3d") {
        return Err("--lod game writes a Poseidon .p3d".into());
    }
    let count: u32 = option(args, "--count").unwrap_or_else(|| "1".into()).parse().map_err(|_| "Invalid count")?;
    let options = crate::poseidon::GameOptions {
        prefix: option(args, "--prefix"),
        forest_proxy: args.iter().any(|a| a == "--forest-proxy"),
        budgets,
        opaque_leaves,
        twig_cards,
        card_bend: card_bend(args)?,
        near_leaves: option(args, "--near-leaves")
            .map(|v| v.parse::<usize>().map_err(|_| "Invalid --near-leaves".to_string()))
            .transpose()?,
        trim_cards: trim,
        spray_level,
        leaf_thickness: args.iter().any(|a| a == "--leaf-thickness"),
        baked_vis: args.iter().any(|a| a == "--baked-vis"),
        baked_vis_k: option(args, "--baked-vis-k")
            .map(|v| v.parse::<f32>().map_err(|_| "Invalid --baked-vis-k".to_string()))
            .transpose()?,
    };
    let mut files = vec![];
    let seed = s.seed;
    for n in 0..count {
        s.seed = seed.wrapping_add(n);
        let path = output_name(&out, 0, false, (count > 1).then_some(n), "p3d");
        files.push(crate::poseidon::export_game(&s, &path, &options)?);
    }
    println!("{}", json!({"ok":true,"files":files}));
    Ok(())
}

pub fn output_name(base: &Path, lod: u32, multi: bool, index: Option<u32>, format: &str) -> PathBuf {
    let mut name = base.file_stem().unwrap_or_default().to_string_lossy().to_string();
    if name.is_empty() {
        name = "tree".into()
    }
    if let Some(n) = index {
        name.push_str(&format!("_{n:03}"))
    }
    if multi {
        name.push_str(&format!("_lod{lod}"))
    }
    base.with_file_name(format!("{name}.{format}"))
}
