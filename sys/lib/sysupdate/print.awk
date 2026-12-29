# sysrebuild's second half: from what changed (see its rules) and from what
# this machine has, the commands to print

# read the names of a mkfile's programs, and where it installs them
function readmk(file,	dir, line, more, n, i, a, name, bindir, kind, inc)
{
	dir = file
	sub(/\/mkfile$/, "", dir)
	while((getline line <file) > 0){
		if(line ~ /^BIN=/){
			bindir = substr(line, 5)
			sub(/\$objtype/, objtype, bindir)
		}
		if(line ~ /^<.*mkmany/ || line ~ /\$O\.\$TARGET/)
			kind = "many"
		else if(line ~ /^<[ \t]*\.\.?\//){
			inc = line
			sub(/^<[ \t]*/, "", inc)
			inc = dir "/" inc
			while((getline line <inc) > 0)
				if(line ~ /^<.*mkmany/)
					kind = "many"
			close(inc)
			continue
		}
		if(line ~ /^TARG(ET)?[ \t]*=/){
			sub(/^TARG(ET)?[ \t]*=/, "", line)
			more = 1
		}
		if(!more)
			continue
		more = line ~ /\\$/
		gsub(/#.*|\\$/, "", line)
		n = split(line, a, " ")
		for(i = 1; i <= n; i++){
			name = base(a[i])
			makes[dir, name] = 1
			makers[name] = makers[name] " " dir
		}
	}
	close(file)
	installs[dir] = bindir
	many[dir] = kind == "many"
}

# find the directory an installed program is made in
function place(p,	name, where, n, i, a, dir)
{
	name = base(p)
	where = p
	sub(/\/[^\/]*$/, "", where)
	if(name in odd)
		makers[name] = odd[name]
	n = split(makers[name], a, " ")
	dir = n == 1 ? a[1] : ""
	for(i = 1; i <= n; i++)
		if(installs[a[i]] == where)
			dir = a[i]
	for(i = 1; i <= n && dir == ""; i++)
		if(index(a[i], "/cmd/" base(where) "/") > 0)
			dir = a[i]
	if(dir == "")
		return
	home[p] = dir
	progs[dir] = progs[dir] " " p
}

# where to run mk for dir: some are built whole, their libraries first
function top(dir,	i)
{
	for(i in whole)
		if(index(dir, i "/") == 1)
			return i
	return dir
}

# the tree that dir is in, if one mk can build all of it
function tree(dir)
{
	if(dir ~ "^/sys/src/(cmd|games)(/|$)")
		return dir ~ "^/sys/src/cmd" ? "/sys/src/cmd" : "/sys/src/games"
	return ""
}

function iscompiler(dir)
{
	return dir ~ "^/sys/src/cmd/([0-9kqtv][acl]|cc)$"
}

# ask for a program of dir, or for . which is all of it
function want(list, how, dir, name)
{
	if(dir !~ /^\//)
		dir = "/sys/src/" dir
	if(!many[dir] || !((dir, name) in makes))
		name = "."
	if(top(dir) != dir){
		dir = top(dir)
		name = "."
	}
	# a directory that makes no program is a part of its parent
	while(!(dir in progs) && dir ~ "^/sys/src/(cmd|games)/[^/]+/" && !(dir in installs && installs[dir] != ""))
		sub(/\/[^\/]*$/, "", dir)
	if(!((dir "/mkfile") in src))
		return
	if(dir == "/sys/src/cmd" && name == ".")
		return
	if((tree(dir) in full) && !(list == "changed" && iscompiler(dir)))
		return
	if((dir, name) in asked || (dir, ".") in asked)
		return
	asked[dir, name] = 1
	if(!((list, dir) in goal))
		order[list, ++count[list]] = dir
	goal[list, dir] = goal[list, dir] " " name
	if(how == "force")
		force[list, dir] = 1
}

function why(s)
{
	if(!(s in reason)){
		reason[s] = 1
		nwhy++
		if(nwhy <= 6)
			because = because (nwhy > 1 ? ", " : "") s
	}
}

# is a program of dir among those in goals?
function among(p, dir, goals,	i, n, a)
{
	n = split(goals, a, " ")
	for(i = 1; i <= n; i++)
		if(a[i] == "." || a[i] == base(p))
			return 1
	return 0
}

# Installing copies over the old file, from which the system still reads
# a program that is running: move that away first. What mk needs may be
# among these, so they are copied by hand. ls stops the list before the
# move if the new file is not there
function moves(dir, goals,	d, n, i, a, p, old, new, s)
{
	for(d in progs){
		if(d != dir && top(d) != dir)
			continue
		n = split(progs[d], a, " ")
		for(i = 1; i <= n; i++){
			p = a[i]
			if(!(p in running) || !among(p, dir, goals))
				continue
			old = p
			sub(/[^\/]*$/, "_&", old)
			new = O "." (many[d] ? base(p) : "out")
			if(d != dir)
				new = substr(d, length(dir)+2) "/" new
			s = s " && ls -l " new " && mv " p " " old " && cp " new " " p
		}
	}
	return s
}

function base(p)
{
	sub(/.*\//, "", p)
	return p
}

# mk's arguments, to build or to install
function targets(goals, install,	i, n, a, s)
{
	n = split(goals, a, " ")
	for(i = 1; i <= n; i++){
		if(a[i] == ".")
			return install ? " install" : " all"
		s = s " " (install ? a[i] ".install" : O "." a[i])
	}
	return s
}

# How a program is made anew though its files did not change: without
# objects from before, mk makes new ones for a target named by itself,
# and then finds the installed program older. (mk -a would also make
# files anew that come with the source.)
function build(list, dir,	forced, goals, mv, s, end)
{
	goals = goal[list, dir]
	forced = (list, dir) in force
	mv = moves(dir, goals)
	end = " && mk " (dir == "/sys/src/cmd" ? "cleancmds" : "clean")
	s = "cd " dir
	if(dir in needs){
		s = "cd " needs[dir] " && mk && " s
		end = end " && cd " needs[dir] " && mk clean"
	}
	if(dir ~ "^/sys/src/cmd/upas/")
		end = end " && cd .. && mk clean"
	if(dir ~ "^/sys/src/cmd/[0-9kqtv]c$")
		usedcc = 1
	if(dir in leaves)
		end = end " && cd " leaves[dir] " && mk clean"
	if(dir in dirty)
		s = s " && mk " (dir == "/sys/src/cmd" ? "cleancmds" : "clean")
	if(forced || mv != "")
		s = s " && mk" targets(goals, 0) mv
	if(dir in dirty)
		print "# removes the objects that are there now"
	command(s " && mk" targets(goals, 1) end)
}

# Build all of a tree: mk all makes new objects even for programs whose
# files did not change, and mk install then finds the installed ones older
function buildtree(dir,	d, n, i, a)
{
	for(d in dirty)
		if(tree(d) == dir){
			print "# removes the objects that are there now"
			command("cd " dir " && mk clean")
			break
		}
	if(dir == "/sys/src/cmd")
		print "# the objects take some 250 MB until mk clean"
	command("cd " dir " && mk all")
	delete whole
	whole[dir] = 1
	n = split(moves(dir, "."), a, " && ls -l ")
	for(i = 2; i <= n; i++)
		command("ls -l " a[i])
	command("mk install && mk clean")
}

# the list ends where something fails
function command(s)
{
	print s " || exit"
}

function section(title)
{
	print ""
	print "# " title
}

BEGIN{
	# whose mkfiles don't name them plainly
	odd["cwfs64x"] = "/sys/src/cmd/cwfs/cwfs64x"
	odd["vmxgdb"] = "/sys/src/cmd/vmx"

	# uses a library that another directory makes
	needs["/sys/src/cmd/scat"] = "/sys/src/cmd/map/libmap"

	# builds a library in another directory and leaves it there
	leaves["/sys/src/cmd/bzfs"] = "/sys/src/cmd/bzip2/lib"

	whole["/sys/src/cmd/nusb"] = 1
	whole["/sys/src/cmd/audio"] = 1
	whole["/sys/src/cmd/postscript"] = 1
}

$1=="lib" || $1=="ape"{
	key = $1 " " $2
	if(!(key in libs)){
		libs[key] = 1
		liborder[++nlibs] = key
	}
	if($3 != "-")
		object[key, $3] = 1
	next
}
$1=="func"{ changed[$2, $3] = 1; next }
$1=="make" || $1=="force"{ asks[++nasks] = $0; next }
$1=="compiler"{ compiler[$2] = 1; next }
$1=="kernel"{ kfiles[++nkfiles] = $2; next }
$1=="loader"{ loader[$2] = 1; next }
$1=="header"{ headers = headers " " $2; next }
$1=="src"{
	src[$2] = 1
	if($2 ~ /\/mkfile$/)
		readmk($2)
	else if($2 ~ "^/sys/src/cmd/[^/]*$"){
		name = base($2)
		sub(/\..*/, "", name)
		makes["/sys/src/cmd", name] = 1
		makers[name] = makers[name] " /sys/src/cmd"
	}
	next
}
$1=="bin"{ bins[++nbins] = $2; next }
$1=="object"{
	d = $2
	sub(/\/[^\/]*$/, "", d)
	dirty[d] = 1
	dirty[top(d)] = 1
	next
}
$1=="part"{ part = $2; next }
$1=="running"{ running[$2] = 1; next }
$1=="kdir"{ kdirs[$2] = 1; next }
$1=="kword"{ kword[$2] = 1; next }
$1=="boot"{ inboot[$2] = 1; next }

# ar kind name object: [address] type symbol
$1=="ar"{
	key = $2 " " $3
	obj = $4
	sub(/\.[^.]*:$/, "", obj)
	if($(NF-1) !~ /[TDB]/)
		next
	if((key, "*") in object || (key, obj) in object && ((obj, "*") in changed || (obj, $NF) in changed))
		origin[$2, $NF] = $3 "/" obj
	next
}

# sym file address type symbol
$1=="sym"{
	if($(NF-1) !~ /[TDB]/)
		next
	if($NF == "_apemain")
		isape[$2] = 1
	for(i = 1; i <= 2; i++){
		kind = i == 1 ? "lib" : "ape"
		if(!((kind, $NF) in origin))
			continue
		o = kind " " origin[kind, $NF]
		if(!(($2, o) in uses)){
			uses[$2, o] = 1
			with[$2] = with[$2] "\n" o
			if(!(o in funcs))
				origins[++norigins] = o
		}
		if(!((o, $NF) in listed)){
			listed[o, $NF] = 1
			funcs[o] = funcs[o] " " $NF
		}
	}
}

# the changed library file in program p that the fewest programs have
function rarest(p,	i, n, a, best)
{
	n = split(with[p], a, "\n")
	for(i = 2; i <= n; i++){
		if(a[i] !~ (p in isape ? "^ape" : "^lib"))
			continue
		if(best == "" || users[a[i]] < users[best])
			best = a[i]
	}
	return best
}

END{
	many["/sys/src/cmd"] = 1
	installs["/sys/src/cmd"] = bin
	for(i = 1; i <= nbins; i++)
		if(base(bins[i]) !~ /^_/)
			place(bins[i])

	# what has a changed library function in it
	for(i in uses){
		split(i, a, SUBSEP)
		users[a[2]]++
	}
	for(p in with)
		if(base(p) !~ /^_/ && (o = rarest(p)) != ""){
			cause[p] = o
			if(p in home)
				stale[tree(home[p])]++
		}

	# where that is most of a tree, build it all
	for(p in home)
		have[tree(home[p])]++
	for(t in stale)
		if(t != "" && 2*stale[t] > have[t])
			full[t] = 1

	# what changed itself
	for(i = 1; i <= nasks; i++){
		split(asks[i], a, " ")
		want("changed", a[1], a[2], a[3])
	}
	for(d in installs)
		if(d ~ "^/sys/src/cmd/[0-9kqtv][acl]$" && substr(d, length(d)) in compiler)
			want("changed", "force", d, ".")

	kfile = "/" objtype "/" kern
	for(p in cause){
		if(p == kfile){
			split(cause[p], a, "[ /]")
			if(a[2] in kword)
				why(a[2])
		} else if(p in home)
			want(cause[p], "force", home[p], base(p))
		else
			elsewhere = elsewhere " " p
	}

	for(i = 1; i <= nkfiles; i++){
		f = kfiles[i]
		if(f ~ /^\//){
			why(f)
			continue
		}
		split(f, a, "/")
		if(!(a[1] in kdirs) && "/sys/src/9/" a[1] != kdir)
			continue
		name = base(f)
		stem = name
		sub(/\.[^.]*$/, "", stem)
		short = stem
		sub(/^dev/, "", short)
		# another configuration's file
		if(name !~ /\./ && name != conf && name != "mkfile")
			continue
		# a driver counts if the configuration has it
		if(name ~ /\.[cs]$/ && a[1] != "ip" && a[1] != "boot")
			if(!(stem in kword) && !(short in kword))
				continue
		why(f)
	}
	for(p in home){
		b = base(p)
		if(!(b in inboot) && b != "factotum" && b != "paqfs")
			continue
		d = top(home[p])
		if((tree(d) in full) || (d, ".") in asked || (d, b) in asked)
			why(b)
	}

	# compilers first, then what they compile
	n = count["changed"]
	for(i = 1; i <= n; i++){
		d = order["changed", i]
		if(!iscompiler(d))
			continue
		if(!tools++)
			section("compilers; what they built before keeps working")
		build("changed", d)
	}
	if(nlibs > 0)
		section("libraries")
	for(i = 1; i <= nlibs; i++){
		split(liborder[i], a, " ")
		dir = "/sys/src/" (a[1] == "ape" ? "ape/lib/" : "") a[2]
		command("cd " dir " && mk install && mk clean")
	}
	for(i = 1; i <= n; i++){
		d = order["changed", i]
		if(iscompiler(d))
			continue
		if(!nprogs++)
			section("programs")
		build("changed", d)
	}

	for(d in full){
		section("all of " d ", as most of it has something from a changed library")
		buildtree(d)
	}

	# those with the fewest users first
	for(i = 2; i <= norigins; i++)
		for(j = i; j > 1 && users[origins[j]] < users[origins[j-1]]; j--){
			o = origins[j]
			origins[j] = origins[j-1]
			origins[j-1] = o
		}
	for(i = 1; i <= norigins; i++){
		o = origins[i]
		if(count[o] == 0)
			continue
		if(!nlinks++)
			section("programs to link again, for what changed in a library;\n# until then they work as before")
		s = funcs[o]
		if(split(s, a, " ") > 5)
			s = " " a[1] " " a[2] " " a[3] " and others"
		section(substr(o, 5) ":" s)
		for(j = 1; j <= count[o]; j++)
			build(o, order[o, j])
	}
	if(usedcc){
		section("what the compilers share")
		command("cd /sys/src/cmd/cc && mk clean")
	}
	if(elsewhere != ""){
		section("the same, for programs not found in /sys/src")
		print "#" elsewhere
	}
	if(headers != ""){
		section("changed headers; programs built with the old ones work as before")
		print "#" headers
	}
	for(i in loader){
		section("boot loader for " (i == "efi" ? "EFI" : i) " machines; this does not copy it to the boot partition")
		command("cd /sys/src/boot/" i " && mk install && mk clean")
	}
	if(nwhy > 0 && kdir != ""){
		if(nwhy > 6)
			because = because " and " nwhy-6 " more"
		section("kernel, for " because)
		command("cd " kdir " && mk 'CONF=" conf "'")
		kernel()
	}
}

# how to try a kernel before it is installed
function kernel(	raw)
{
	print "#"
	print "# Now by hand. Restart with it. Nothing is installed yet, so if it fails,"
	print "# switching the machine off and on brings the old one back."
	print "#	fshalt -r " kdir "/" kern
	print "# Once it runs well, install it:"
	print "#	cd " kdir
	print "#	mk 'CONF=" conf "' install"
	if(kern ~ /^s/){
		# the boot loader takes the raw one
		raw = substr(kern, 2)
		print "#	9fs pidos"
		print "#	test -e /n/pidos/_" raw " || cp /n/pidos/" raw " /n/pidos/_" raw
		print "#	cp " raw " /n/pidos/" raw
	} else {
		if(part == ""){
			print "# (no boot partition with " kern " was found: this is a guess)"
			part = "9fat"
		}
		print "#	bind -a '#S' /dev"
		print "#	mk 'CONF=" conf "' install." part
	}
	print "#	mk 'CONF=" conf "' clean"
}
