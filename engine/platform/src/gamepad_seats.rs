use plana_core::input::MAX_LOCAL_PLAYERS;

/// Which local player holds which gamepad. A gamepad stays with its player until it is unplugged. With fewer gamepads
/// than players the later players get them, because player 0 also has the keyboard.
pub struct GamepadSeats {
    connected: Vec<u32>,
    gamepad_of_player: Vec<Option<u32>>,
}

impl Default for GamepadSeats {
    fn default() -> Self {
        Self {
            connected: Vec::new(),
            gamepad_of_player: vec![None],
        }
    }
}

impl GamepadSeats {
    pub fn set_players(&mut self, count: usize) {
        assert!(
            (1..=MAX_LOCAL_PLAYERS).contains(&count),
            "{count} local players: 1 to {MAX_LOCAL_PLAYERS}"
        );
        if count == self.gamepad_of_player.len() {
            return;
        }
        let seated = count.min(self.connected.len());
        self.gamepad_of_player = vec![None; count - seated];
        self.gamepad_of_player
            .extend(self.connected[..seated].iter().copied().map(Some));
    }

    pub fn connect(&mut self, gamepad: u32) {
        if self.connected.contains(&gamepad) {
            return;
        }
        self.connected.push(gamepad);
        if let Some(seat) = self
            .gamepad_of_player
            .iter_mut()
            .rev()
            .find(|seat| seat.is_none())
        {
            *seat = Some(gamepad);
        }
    }

    pub fn disconnect(&mut self, gamepad: u32) {
        self.connected.retain(|&other| other != gamepad);
        if let Some(player) = self.find_player(gamepad) {
            self.gamepad_of_player[player] = self
                .connected
                .iter()
                .copied()
                .find(|&other| self.find_player(other).is_none());
        }
    }

    pub fn find_player(&self, gamepad: u32) -> Option<usize> {
        self.gamepad_of_player
            .iter()
            .position(|&seat| seat == Some(gamepad))
    }
}
