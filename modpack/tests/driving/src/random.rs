//! One MT19937 stream per trial. Changing the order of draws changes what every seed means.

pub struct Stream {
    words: [u32; 624],
    index: usize,
}

impl Stream {
    pub fn new(seed: u32) -> Self {
        let mut words = [0; 624];
        words[0] = seed;
        for i in 1..624 {
            let x: u32 = words[i - 1];
            words[i] = (x ^ (x >> 30)).wrapping_mul(1812433253).wrapping_add(i as u32);
        }
        Self { words, index: 0 }
    }

    /// Twists on demand: most worlds only consume the first 60 or so words.
    pub fn draw(&mut self) -> u32 {
        let i = self.index;
        self.index = (i + 1) % 624;
        let pair = (self.words[i] & 0x80000000) | (self.words[self.index] & 0x7fffffff);
        let mut y = self.words[(i + 397) % 624] ^ (pair >> 1);
        if pair & 1 != 0 {
            y ^= 0x9908b0df;
        }
        self.words[i] = y;
        y ^= y >> 11;
        y ^= (y << 7) & 0x9d2c5680;
        y ^= (y << 15) & 0xefc60000;
        y ^ (y >> 18)
    }

    /// Both ends included.
    pub fn pick(&mut self, lo: i32, hi: i32) -> i32 {
        lo + (self.draw() % (hi - lo + 1) as u32) as i32
    }

    pub fn real(&mut self, lo: f32, hi: f32) -> f32 {
        lo + (hi - lo) * self.pick(0, 10000) as f32 * 0.0001
    }

    pub fn coin(&mut self) -> bool {
        self.pick(0, 1) != 0
    }

    pub fn side(&mut self) -> f32 {
        if self.coin() { 1.0 } else { -1.0 }
    }
}

#[test]
fn standard_sequence_including_the_second_twist() {
    let mut r = Stream::new(5489);
    assert_eq!(r.draw(), 3499211612);
    assert_eq!(r.draw(), 581869302);
    for _ in 2..1000 {
        r.draw();
    }
    assert_eq!(r.draw(), 2500741117);
}
