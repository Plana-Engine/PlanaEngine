//! What a screen shows of a memo. The rules are in `memos`.

use plana_gameplay::game::GameTypes;
use plana_world::{Reflect, ViewModel};

use crate::interaction_showcase::memos::{MemoInHand, memo_text_key};

/// Showcase: the memo that the player reads
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct MemoViewModel {
    /// While the player keeps looking at a memo they read
    pub shown: bool,
    pub text: String,
}

fn memo_view_model(memo: MemoInHand) -> MemoViewModel {
    let memo = memo.find();
    MemoViewModel {
        shown: memo.is_some(),
        text: memo.map(memo_text_key).unwrap_or_default(),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(memo_view_model);
}
