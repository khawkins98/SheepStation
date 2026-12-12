package main

const (
	width  = 256
	height = 128
)

// One QuickDraw BitMap, MSB first. Coordinates may extend off the canvas.
type bitmap [width * height / 8]byte

func (b *bitmap) ink(x, y, level int) {
	if uint(x) >= width || uint(y) >= height {
		return
	}
	// Ordered dithering gives a fixed texture across consecutive repaints.
	threshold := [16]int{0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5}
	i := y*(width/8) + x/8
	mask := byte(0x80) >> (x & 7)
	if level > threshold[(y&3)*4+(x&3)] {
		b[i] |= mask
	} else {
		b[i] &= ^mask
	}
}

// Toggle a sparkle so a second click on the same spot erases it.
func (b *bitmap) spark(cx, cy int) {
	const r = 6
	var mask bitmap
	for y := -r; y <= r; y++ {
		for x := -r; x <= r; x++ {
			if x*y == 0 || abs(x)+abs(y) <= r/2 || abs(x) == 2 && abs(y) == 2 {
				mask.ink(cx+x, cy+y, 16)
			}
		}
	}
	for i := range mask {
		b[i] ^= mask[i]
	}
}

func abs(n int) int {
	if n < 0 {
		return -n
	}
	return n
}

// A repeatable stipple pattern keeps ripples and rock faces in place.
func noise(x, y int) int {
	n := uint32(x)*0x9e3779b9 + uint32(y)*0x165667b1
	n = (n ^ (n >> 15)) * 0x85ebca6b
	return int(n >> 24)
}

func (b *bitmap) pine(cx, base, h int) {
	for dy := 0; dy < h; dy++ {
		branches := 1 + h/6
		radius := dy/7 + dy%branches/3
		for dx := -radius; dx <= radius; dx++ {
			if dx == 0 || abs(dx) < radius-1 || noise(cx+dx, dy) > 58 {
				b.ink(cx+dx, base-h+dy, 16)
			}
		}
	}
}

func (b *bitmap) alpine(t int) {
	sx, sy := 121+2*t, 45-abs(6-t)*3
	for x := 0; x < width; x++ {
		dx := x - sx
		for y := 0; y < 74; y++ {
			d2 := dx*dx + (y-sy)*(y-sy)
			tone := max(0, 7-y/4)
			if d2 < 25*25 {
				tone = 0
				if d2 < 22*22 && (y < sy || y%5 != 0) {
					tone = 16
				}
			}
			b.ink(x, y, tone)
		}
	}

	// The asymmetric snow caps share a ridge line with the shadowed faces.
	peaks := [][3]int{{22, 31, 9}, {110, 47, 10}, {169, 29, 12}, {247, 20, 10}, {67, 11, 11}, {202, 15, 13}}
	for _, p := range peaks {
		for x := 0; x < width; x++ {
			dx := x - p[0]
			ridge := p[1] + abs(dx)*p[2]/10 + noise(x/4, p[0])/73 + noise(x, p[0])/110
			for y := ridge; y < 74; y++ {
				depth := y - p[1]
				lit := dx > 0
				if p[0] > 130 {
					lit = !lit
				}
				tone := 14 - depth/20
				snow := depth < 20+noise(x/4, p[1])/42+noise(x, 3)/48
				if lit {
					tone -= 8
				}
				if snow {
					tone -= 5
				}
				if y == ridge || !lit && (dx+depth/3+noise(y, p[0])/130)%8 == 0 {
					tone = 16
				}
				b.ink(x, y, tone)
			}
		}
	}
	for x := 0; x < width; x++ {
		shore := 57 + min(x, width-x)/9 + noise(x/6, 5)/65
		b.pine(x, shore+6, 3+noise(x, 6)/28)
		for y := shore + 5; y < height; y++ {
			shade := 16
			if y >= 74 {
				spread := 17 + (y-74)/2
				shade = 2 + noise(x/8, y+t)/68
				if abs(x-sx) < spread+noise(x/12, y+t)/10-14 {
					shade = 0
				}
				if noise(x/9, y+2*t) < 28 {
					shade = 14
				}
			}
			b.ink(x, y, shade)
		}
	}
	// Paint the near shore after the water so it cannot clip branches.
	for x := 0; x < width; x++ {
		edge := min(x, width-1-x)
		bank := 96 + edge/3 + noise(x/6, 9)/48
		if edge < 97 {
			if x%13 == 6 {
				b.pine(x, bank+4, (99-edge)/3+noise(x, 1)/12)
			}
			for y := bank; y < height; y++ {
				b.ink(x, y, 16)
			}
		}
	}
	// A small flock over the pass.
	for i := 0; i < 3; i++ {
		for x := -4; x <= 4; x++ {
			y := 20 + i%2*8 - abs(x)/2
			b.ink(157+i*13+t+x, y, 16)
			b.ink(157+i*13+t+x, y+1, 16)
		}
	}
}

func (b *bitmap) orbit(t int) {
	for i := range b {
		b[i] = 0xff
	}
	for i := 0; i < 168; i++ {
		x, y := noise(i, 10), noise(i, 11)/2
		r := 0
		if i%16 == 0 {
			r = 2 + i%3
		}
		for d := -r; d <= r; d++ {
			b.ink(x+d, y, 0)
			b.ink(x, y+d, 0)
		}
	}
	// Saturn's inclined rings pass behind the northern hemisphere and
	// obscure the southern one. Light falls from the upper left.
	for y := 0; y < height; y++ {
		for x := 0; x < width; x++ {
			u, v := x-131, y-65
			dy := v + u/3
			r2 := u*u + v*v
			if r2 <= 49*49 {
				band := (dy + u*u/400 + t*3 + 100) % 31
				shade := 3 + (u+v)/8
				if band < 6 {
					shade += 4
				}
				if band == 8 || band == 24 {
					shade += 2
				}
				if band > 24 {
					shade -= 4
				}
				if r2 > 47*47 {
					shade = 0
				}
				b.ink(x, y, shade)
			}
			ring := u*u + dy*dy*18
			if ring >= 57*57 && ring < 114*114 && (r2 > 49*49 || dy >= 0) {
				shade := 0
				switch {
				case ring < 66*66 || ring >= 86*86 && ring < 93*93 || ring >= 107*107:
					shade = 16
				case ring < 73*73 || ring >= 98*98:
					shade = 6
				case ring > 80*80:
					shade = 2
				}
				b.ink(x, y, shade)
			}
			// A crescent satellite crosses the upper left as time advances.
			mx, my := x-27-4*t, y-28+t
			if mx*mx+my*my < 14*14 {
				shade := 0
				if (mx-6)*(mx-6)+(my+3)*(my+3) < 12*12 {
					shade = 16
				}
				b.ink(x, y, shade)
			}
		}
	}
}
