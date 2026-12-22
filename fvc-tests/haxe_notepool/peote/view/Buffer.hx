package peote.view;

class Buffer<T> {
	private var _maxElements:Int = 0;
	private var _elements:Array<T> = [];
	private var _growSize:Int = 0;

	public function new() {}

	public function addElement(element:T):Void {}
	public function changeBufferSize(size:Int):Void {}
}
