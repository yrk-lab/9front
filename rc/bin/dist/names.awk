# sorted names in, a proto of exactly these names out
{
	n = split($1, a, "/")
	path = tabs = ""
	for(i = 1; i <= n; i++){
		path = path "/" a[i]
		if(!(path in seen))
			print tabs a[i]
		seen[path] = 1
		tabs = tabs "\t"
	}
}
