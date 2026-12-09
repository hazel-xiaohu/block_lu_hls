lassign $argv xsa ws
file mkdir $ws
setws $ws
set name pb_paged_w64
platform create -name $name -hw $xsa -proc psu_cortexa53_0 -os standalone -out $ws
platform active $name
domain active standalone_domain
bsp setlib -name xilffs
bsp regenerate
platform generate
puts "PAGED_PLATFORM_GENERATED"
exit
