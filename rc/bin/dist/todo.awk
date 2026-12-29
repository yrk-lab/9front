# files mine, exists and new in, the commands of the pull out.
# Files are copied and removed many at a time, a process for each is slow.
# Some file servers change a file's time with its name or mode, so the
# time is set last.

function quote(s) { return "'" s "'" }
# nobody but the owner may write
function mode(m,	i, c, s) {
	m = substr(m, length(m)-2)
	for(i = 1; i <= 3; i++){
		c = substr(m, i, 1)
		s = s (i > 1 && c ~ /[2367]/ ? c-2 : c)
	}
	return s
}
function dir(p) { sub("/[^/]*$", "", p); return p }
function name(p) { sub(".*/", "", p); return p }
function copy(where) {
	print "cp -x" copies[where] " " quote(where)
	delete copies[where]
}
function remove() {
	if(removals != "")
		print "rm -f" removals
	removals = ""
}
FILENAME ~ /mine$/ { mine[$2] = $1; next }
FILENAME ~ /exists$/ { exists[$1] = 1; next }
{
	to = quote(soft "/" $2)
	from = quote(src "/" $3)
	old = soft "/" $2
	sub("/[^/]*$", "/_&", old)
	sub("/_/", "/_", old)
	old = quote(old)
	isdir = $4 ~ /^20000000/
	isbin = $2 ~ "^[^/]*/bin/"
}
$1 != "d" || length(removals) > 4000 { remove() }
$2 in mine && $1 != "m" {
	what = mine[$2] == "d" ? "removed here, left out" : "edited here, kept"
	say = "echo " quote("! " $2 ": " what)
	if($1 == "d")
		print say
	else
		print "if(cmp -s " from " " to " >[2]/dev/null) touch -t " $5 " " to "\nif not " say
	next
}
$1 == "d" {
	removals = removals " " to
	if(isbin)
		removals = removals " " old
	next
}
isdir {
	if(!($2 in exists))
		print "mkdir -p " to
	next
}
$1 == "m" {
	if($2 in exists)
		print "chmod " mode($4) " " to
	if($2 in exists && !($2 in mine))
		print "touch -t " $5 " " to
	next
}
!($2 in exists) && mode($4) == $4 && name($2) == name($3) {
	where = dir(soft "/" $2)
	copies[where] = copies[where] " " from
	if(length(copies[where]) > 4000)
		copy(where)
	next
}
!($2 in exists) {
	print "cp -x " from " " to
	if(mode($4) != $4)
		print "chmod " mode($4) " " to "\ntouch -t " $5 " " to
	next
}
{
	# a new file beside the old one, then rename; a program that
	# may be running stays as _name until the next pull
	new = quote(soft "/" $2 ".new")
	print "if(! cmp -s " from " " to " >[2]/dev/null){"
	print "cp -x " from " " new
	if(isbin){
		print "rm -f " old
		print "mv " to " " old
	}
	print "mv " new " " to "\n}"
	print "chmod " mode($4) " " to
	print "touch -t " $5 " " to
}
END {
	remove()
	for(where in copies)
		copy(where)
}
