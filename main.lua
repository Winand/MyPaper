local function main()
    print("Hello from MyPaperS31!")
    print(_VERSION)

    local result = 6 * 7
    print("The answer is " .. result)
	
	log.info("Hello from native firmware!")
	log.warn("It's a warning.")
	log.error("It's a error.")
	
	print("SYSTEM INFO")
	print("Version " .. system.version())
	print("Free heap " .. system.free_heap().."b")
end

main()
