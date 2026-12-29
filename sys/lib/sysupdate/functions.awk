# which functions of a C file changed: reads diff -n, whose lines are
#	old:first,last c new:first,last
# and prints "func stem name" for each, or * for all of the file

function mark(range,	i, a)
{
	sub(/.*:/, "", range)
	if(split(range, a, ",") == 1)
		a[2] = a[1]
	for(i = a[1]+0; i <= a[2]+0; i++)
		hit[i] = 1
}

function say(name)
{
	if(!(name in said))
		print "func", stem, name
	said[name] = 1
}

# a function starts with its name in the first column, after a line
# with its type, and ends with a brace there
function scan(file,	n, line, name, type, early)
{
	name = ""
	early = 0
	while((getline line <file) > 0){
		n++
		if(name == "" && line ~ /^[A-Za-z_][A-Za-z0-9_]*\(/){
			name = line
			sub(/\(.*/, "", name)
			if(type ~ /static/)
				name = "*"
			if(early)
				say(name)
		}
		if(n in hit){
			if(name != "")
				say(name)
			else if(line ~ /^[A-Za-z_][A-Za-z0-9_ \t*]*$/)
				early = 1
			else if(line !~ /^[ \t]*$/)
				say("*")
		}
		if(name != "" && line ~ /^}/){
			name = ""
			early = 0
		}
		type = line
	}
	close(file)
}

$2 ~ /^[acd]$/ && $1 ~ /:[0-9,]+$/ && $3 ~ /:[0-9,]+$/{
	if($2 != "a")
		mark($1)
	if($2 != "d")
		later[++nlater] = $3
}

END{
	scan(old)
	for(i in hit)
		delete hit[i]
	for(i = 1; i <= nlater; i++)
		mark(later[i])
	scan(new)
}
