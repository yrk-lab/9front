# places, then lines of replica/updatedb -l: check each file, and print
#	verb name source mode time top
# where top is the file or directory right under the place.
# The places themselves belong to no program and are left out.

function up(p) { return sub("/[^/]*$", "", p) ? p : "" }
function bad(why) { print prog ": " $2 ": " why >"/fd/2"; err = 1 }

FILENAME ~ /places$/ {
	if(NF == 2){
		kind[$1] = $2
		for(p = $1; p != ""; p = up(p))
			skip[p] = 1
	}
	next
}
{ isdir = $4 ~ /^20000000/ }
$2 == "" || (isdir && $2 in skip) { next }
$2 ~ /['$*%=#]/ || $2 ~ "(^|/)[+]($|/)" { bad("name not allowed"); next }
$2 ~ "[.]local($|/)" { bad("names in .local belong to the machine"); next }
!isdir && length($4) > 3 { bad("mode " $4 " not allowed"); next }
{
	for(p = up($2); p != "" && !(p in kind); p = up(p))
		;
	if(p == ""){ bad("not a place for programs"); next }
	top = substr($2, length(p)+2)
	inside = sub("/.*", "", top)
	if(kind[p] == "own" && (top != prog || !(isdir || inside))){
		bad("only a directory " p "/" prog " may be there")
		next
	}
	print $1, $2, ($3 == "-" ? $2 : $3), $4, $7, p "/" top
}
END { if(err) exit 1 }
