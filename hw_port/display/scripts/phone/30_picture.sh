#!/bin/bash
# Display bring-up, step 3: put a known picture into the framebuffer.
# THE USER MUST WATCH THE SCREEN. Harmless: it only writes pixels to /dev/fb0;
# the text console draws over it again when it prints something.
#
#   30_picture.sh white | black | red | green | blue | bars
#
# "bars" = eight vertical colour bars (white yellow cyan green magenta red blue
# black) over the top half and a white/black checker of 60 pixel squares below:
# tells a working picture from a tinted or torn one.
FB=/dev/fb0
S=/sys/class/graphics/fb0
[ -c $FB ] || { echo "no $FB"; exit 1; }
set -- "${1:-white}" $(tr ',' ' ' < $S/virtual_size) "$(cat $S/bits_per_pixel)" "$(cat $S/stride)"
echo "fb0: $2 x $3, $4 bpp, stride $5"
[ "$4" = 32 ] || { echo "only 32 bpp is handled"; exit 1; }
# unblank (does nothing if the console is not blanked)
echo 0 > $S/blank 2>/dev/null
perl -e '
my ($what, $w, $h, $bpp, $stride) = @ARGV;
my %c = (white => [255,255,255], black => [0,0,0], red => [255,0,0],
         green => [0,255,0], blue => [0,0,255]);
my @bars = ([255,255,255],[255,255,0],[0,255,255],[0,255,0],[255,0,255],[255,0,0],[0,0,255],[0,0,0]);
my $pad = "\0" x ($stride - 4 * $w);
open(my $fb, ">", $ENV{FBDEV} // "/dev/fb0") or die "open: $!";
binmode $fb;
sub px { my ($r,$g,$b) = @{$_[0]}; return pack("C4", $b, $g, $r, 255); }   # XRGB8888, little endian
my $barline = join "", map { px($bars[int($_ * 8 / $w)]) } 0 .. $w - 1;
my @chk = map { my $o = $_; join "", map { px((int($_ / 60) + $o) % 2 ? [255,255,255] : [0,0,0]) } 0 .. $w - 1 } 0, 1;
for my $y (0 .. $h - 1) {
	my $line;
	if (exists $c{$what}) {
		$line = px($c{$what}) x $w;
	} elsif ($y < $h / 2) {
		$line = $barline;
	} else {
		$line = $chk[int($y / 60) % 2];
	}
	print $fb $line, $pad;
}
close $fb;
' "$1" "$2" "$3" "$4" "$5" && echo "picture '$1' written. LOOK AT THE SCREEN."
