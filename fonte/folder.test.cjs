const assert = require("node:assert/strict");
const html = require("node:fs").readFileSync(__dirname + "/index.html","utf8");
const script = html.split("<script>")[1].split("</script>")[0];
new Function(script);
const {folderEntries, episodeMatch} = new Function(
  script.slice(script.indexOf("const web ="),script.indexOf("};",script.indexOf("const web ="))+2)
  + script.slice(script.indexOf("const videoFile ="),script.indexOf("let folderRequest"))
  + "return {folderEntries,episodeMatch}")();
const id = "tt0214341:8:12";
const files = folderEntries({base:"https://example.org/season/",body:JSON.stringify({files:[
  "DBZ.S08E120.mkv", "DBZ.S08E2.mkv", "sub.srt", "http://example.org/a.mp4",
  {url:"play?file=12",name:"Dragon Ball Z S08E12.mkv"}
]})});
assert.equal(files.length,3);
assert.equal(files[0][1],"DBZ.S08E2.mkv");
assert.deepEqual(files.filter(([,name])=>episodeMatch(name,id)).map(([url])=>url),
  ["https://example.org/season/play?file=12"]);
assert(episodeMatch("DBZ 8x12.mp4",id));
assert(!episodeMatch("DBZ S07E12.mp4",id));
console.log("OK");
